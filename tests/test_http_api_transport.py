# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Itamar Shalev
"""Exercise the real FastCGI transport, without camera APIs or OpenCV.

Build the fixture with the host's libfcgi, then pass its absolute path:
  c++ -std=c++17 -Wall -Wextra -Werror -pthread -Iapp \\
      app/http_api.cpp tests/http_api_fixture.cpp -lfcgi -o /tmp/facelab-http-fixture
  python3 tests/test_http_api_transport.py /tmp/facelab-http-fixture

The fixture is test-only and must not be packaged into the ACAP.
"""

from __future__ import annotations

import json
import os
from pathlib import Path
import re
import shutil
import socket
import stat
import struct
import subprocess
import sys
import tempfile
import time


def record(kind: int, content: bytes = b"") -> bytes:
    return struct.pack("!BBHHBB", 1, kind, 1, len(content), 0, 0) + content


def encoded_length(length: int) -> bytes:
    return bytes([length]) if length < 128 else struct.pack("!I", length | 0x80000000)


def encode_params(values: dict[str, str]) -> bytes:
    encoded = bytearray()
    for key, value in values.items():
        name, item = key.encode(), value.encode()
        encoded.extend(encoded_length(len(name)) + encoded_length(len(item)) + name + item)
    return bytes(encoded)


def receive_exact(connection: socket.socket, size: int) -> bytes:
    result = bytearray()
    while len(result) < size:
        chunk = connection.recv(size - len(result))
        if not chunk:
            raise AssertionError("FastCGI connection closed before the response completed")
        result.extend(chunk)
    return bytes(result)


def receive_response(connection: socket.socket) -> bytes:
    output = bytearray()
    while True:
        version, kind, request_id, size, padding, _ = struct.unpack(
            "!BBHHBB", receive_exact(connection, 8))
        assert version == 1 and request_id == 1
        content = receive_exact(connection, size)
        if padding:
            receive_exact(connection, padding)
        if kind == 6:
            output.extend(content)
        elif kind == 3:
            return bytes(output)


class Fixture:
    def __init__(self, executable: str, path: Path):
        self.path = path
        self.csrf_token: str | None = None
        environment = dict(os.environ, FCGI_SOCKET_NAME=str(path))
        self.process = subprocess.Popen(
            [executable], env=environment, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.PIPE, text=True,
        )
        assert self.process.stdout is not None
        if self.process.stdout.readline().strip() != "READY":
            self.process.wait(timeout=5)
            assert self.process.stderr is not None
            raise AssertionError(self.process.stderr.read())

    def connect(self, values: dict[str, str], keep_connection: bool = False) -> socket.socket:
        connection = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        connection.settimeout(8)
        connection.connect(str(self.path))
        connection.sendall(record(1, struct.pack("!HB5x", 1, int(keep_connection))))
        parameters = encode_params(values)
        for start in range(0, len(parameters), 60000):
            connection.sendall(record(4, parameters[start : start + 60000]))
        connection.sendall(record(4))
        return connection

    def request(self, method: str = "GET", query: str = "op=state", body: bytes = b"",
                replace: dict[str, str | None] | None = None) -> tuple[int, dict[str, str], bytes]:
        values = {
            "REQUEST_METHOD": method,
            "QUERY_STRING": query,
            "HTTP_HOST": "10.0.0.23",
            "HTTPS": "on",
            "SERVER_PORT": "443",
            "CONTENT_LENGTH": str(len(body)),
        }
        if method == "POST":
            values.update({"CONTENT_TYPE": "application/json",
                           "HTTP_X_FACELAB_REQUEST": "1",
                           "HTTP_ORIGIN": "https://10.0.0.23",
                           "HTTP_SEC_FETCH_SITE": "same-origin"})
            if self.csrf_token is not None:
                values["HTTP_X_FACELAB_CSRF"] = self.csrf_token
        for key, value in (replace or {}).items():
            if value is None:
                values.pop(key, None)
            else:
                values[key] = value
        with self.connect(values) as connection:
            try:
                for start in range(0, len(body), 60000):
                    connection.sendall(record(5, body[start : start + 60000]))
                connection.sendall(record(5))
            except BrokenPipeError:
                # The adapter can reject metadata before a body is transmitted.
                pass
            output = receive_response(connection)
        raw_headers, response_body = output.split(b"\r\n\r\n", 1)
        headers: dict[str, str] = {}
        for line in raw_headers.decode("ascii").split("\r\n"):
            key, value = line.split(":", 1)
            assert key.lower() not in headers, "Duplicate response header"
            headers[key.lower()] = value.strip()
        status = int(headers["status"].split()[0])
        assert int(headers["content-length"]) == len(response_body)
        assert headers["cache-control"].startswith("no-store")
        assert headers["x-content-type-options"] == "nosniff"
        assert headers["cross-origin-resource-policy"] == "same-origin"
        assert not any(name.startswith("access-control-") for name in headers)
        return status, headers, response_body

    def session(self, replace: dict[str, str | None] | None = None) -> str:
        status, headers, body = self.request(query="op=session", replace=replace)
        assert status == 200, "Session bootstrap must succeed"
        assert headers["content-type"] == "application/json"
        data = json.loads(body)
        assert data["ok"] is True
        token = data.get("csrf_token")
        assert isinstance(token, str) and re.fullmatch(r"[0-9a-f]{64}", token), "Invalid session token format"
        assert token not in str(headers), "Session token must not appear in response headers"
        self.csrf_token = token
        return token

    def mutations(self) -> int:
        status, _, body = self.request()
        assert status == 200
        assert self.csrf_token is None or self.csrf_token.encode() not in body
        return json.loads(body)["mutation_count"]

    def restart(self) -> None:
        assert self.process.stdin is not None and self.process.stdout is not None
        self.process.stdin.write("restart\n")
        self.process.stdin.flush()
        assert self.process.stdout.readline().strip() == "RESTARTED"

    def stop(self, *, expect_path_removed: bool = True) -> int:
        if self.process.poll() is not None:
            raise AssertionError("Fixture exited unexpectedly")
        output, errors = self.process.communicate("stop\n", timeout=9)
        assert self.process.returncode == 0, errors
        assert output.startswith("STOPPED "), output
        if expect_path_removed:
            assert not os.path.lexists(self.path), "The socket must be removed after stop"
        return int(output.split()[1])

    def abort(self) -> None:
        if self.process.poll() is None:
            self.process.kill()
            self.process.communicate()


def run(executable: str) -> None:
    passed = 0
    skipped = 0
    with tempfile.TemporaryDirectory(prefix="facelab-http-") as directory:
        path = Path(directory) / "api.sock"
        fixture = Fixture(executable, path)
        try:
            def check(expected: int, **kwargs) -> tuple[dict[str, str], bytes]:
                nonlocal passed
                before = fixture.mutations() if kwargs.get("method") == "POST" and expected >= 400 else None
                actual, headers, body = fixture.request(**kwargs)
                operation = kwargs.get("query", "op=state").split("&", 1)[0]
                assert actual == expected, (operation, expected, actual)
                if before is not None:
                    assert fixture.mutations() == before, "A rejected POST must not reach the mutation handler"
                    assert fixture.csrf_token is None or fixture.csrf_token.encode() not in body
                passed += 1
                return headers, body

            check(200)
            first_token = fixture.session()
            assert fixture.session() == first_token, "Bootstrap must not invalidate other open tabs"
            passed += 2
            check(405, method="POST", query="op=session", body=b"{}")
            check(405, method="OPTIONS", query="op=session")
            check(400, query="op=session&csrf_token=" + first_token)
            check(400, query="op=session", body=b"x")
            _, body = check(200, query="op=frame&seq=7")
            assert body == b"\xff\xd8\x00\xff\xd9", "Binary response must be byte-exact"
            headers, _ = check(200, query="op=gallery_export")
            assert headers["content-disposition"] == "attachment; filename=gallery.json"
            for query in ["op=state&op=frame", "op=state&%6fp=frame", "op=state&file=/etc/passwd",
                          "op=state&id=%00", "op=state&id=%Q0", "op=state&", "op=", ""]:
                check(400, query=query)
            check(404, query="op=unapproved")
            check(405, query="op=enroll")
            check(405, method="POST", body=b"{}")
            headers, _ = check(405, method="OPTIONS")
            assert headers["allow"] == "GET, POST"
            for query in ["op=state&id=throw", "op=state&id=header_injection", "op=state&id=cors_override"]:
                _, body = check(500, query=query)
                assert b"sensitive fixture" not in body and b"Injected:" not in body

            post = {"method": "POST", "query": "op=settings", "body": b"{}"}
            check(200, **post)
            check(200, **post, replace={"CONTENT_TYPE": "Application/JSON; charset=utf-8"})
            check(200, **post, replace={"HTTP_ORIGIN": "https://10.0.0.23:443"})
            check(200, **post, replace={"HTTP_ORIGIN": None, "HTTP_SEC_FETCH_SITE": None})
            check(200, **post, replace={"HTTP_HOST": "camera.local:8443", "SERVER_PORT": "8443",
                                       "HTTP_ORIGIN": "https://CAMERA.local:8443"})
            check(200, **post, replace={"HTTP_HOST": "[2001:db8::23]",
                                       "HTTP_ORIGIN": "https://[2001:db8::23]"})
            # A token is obtained by reading the authenticated, no-CORS API.
            # It remains valid when FastCGI drops Fetch Metadata and describes
            # an internal HTTP hop instead of the browser-visible HTTPS origin.
            internal_http = {"HTTPS": None, "REQUEST_SCHEME": "http", "SERVER_PORT": "80"}
            check(200, **post, replace=internal_http)
            check(200, method="POST", query="op=enroll", body=b"{}", replace=internal_http)
            check(200, **post, replace={"HTTPS": None, "SERVER_PORT": None})
            check(200, **post, replace={**internal_http, "HTTP_SEC_FETCH_SITE": None})
            check(200, **post, replace={**internal_http, "HTTP_SEC_FETCH_SITE": "none"})
            check(200, **post, replace={"HTTP_ORIGIN": "http://10.0.0.23",
                                       "HTTP_SEC_FETCH_SITE": None})
            missing_metadata = {"HTTP_HOST": None, "SERVER_NAME": None, "HTTPS": None,
                                "REQUEST_SCHEME": None, "SERVER_PORT": None,
                                "HTTP_SEC_FETCH_SITE": None, "HTTP_ORIGIN": "https://10.0.0.23"}
            rewritten_metadata = {**internal_http, "HTTP_HOST": "127.0.0.1:8080",
                                  "SERVER_NAME": "internal.invalid", "HTTP_SEC_FETCH_SITE": None}
            for metadata in [missing_metadata, rewritten_metadata]:
                assert fixture.session(metadata) == first_token
                passed += 1
                for operation in ["settings", "enroll"]:
                    before = fixture.mutations()
                    _, saved_body = check(200, method="POST", query="op=" + operation,
                                          body=b'{"name":"fixture"}', replace=metadata)
                    assert saved_body == b'{"size":18}'
                    assert fixture.mutations() == before + 1
            # Origin syntax is still constrained. A valid token never permits
            # an explicit cross-site signal or opaque/malformed browser origin.
            for origin in ["null", "https://10.0.0.23/", "https://x@10.0.0.23",
                           "file://10.0.0.23", "https://10.0.0.23?query", "https://10.0.0.23#fragment",
                           "https://[invalid]", "https://10.0.0.23:0", "https://10.0.0.23:65536"]:
                check(403, **post, replace={"HTTP_ORIGIN": origin})
                check(403, query="op=session", replace={"HTTP_ORIGIN": origin})
            for fetch_site in ["cross-site", "same-site", "unexpected"]:
                check(403, **post, replace={"HTTP_SEC_FETCH_SITE": fetch_site})
                check(403, query="op=session", replace={"HTTP_SEC_FETCH_SITE": fetch_site})
                check(403, **post, replace={**missing_metadata, "HTTP_SEC_FETCH_SITE": fetch_site})
            # GET endpoints other than the bootstrap retain their stricter
            # Origin policy; the new write token does not enable CORS reads.
            check(403, replace={"HTTP_ORIGIN": "https://other.example"})
            check(403, replace={"HTTP_ORIGIN": "https://10.0.0.23:444"})
            wrong_token = ("0" if first_token[0] != "0" else "1") + first_token[1:]
            for invalid_token in [None, "", "x", "g" * 64, wrong_token, first_token[:-1],
                                  first_token + "0", "A" * 64, "1" * 4096]:
                check(403, **post, replace={"HTTP_X_FACELAB_CSRF": invalid_token})
                check(403, **post, replace={**missing_metadata, "HTTP_X_FACELAB_CSRF": invalid_token})
            # A credential in the URL never substitutes for the custom header.
            check(400, method="POST", query="op=enroll&csrf_token=" + first_token, body=b"{}",
                  replace={"HTTP_X_FACELAB_CSRF": None})
            # Rejection happens before reading a declared body, as well as
            # before invoking the fixture's mutation handler.
            check(403, method="POST", query="op=enroll", replace={"CONTENT_LENGTH": "123",
                                                                  "HTTP_X_FACELAB_CSRF": None})
            check(403, **post, replace={"HTTP_X_FACELAB_REQUEST": None})
            check(403, **post, replace={"HTTP_X_FACELAB_REQUEST": "true"})
            check(415, **post, replace={"CONTENT_TYPE": "application/x-www-form-urlencoded"})
            check(411, **post, replace={"CONTENT_LENGTH": None})
            check(400, **post, replace={"CONTENT_LENGTH": "3"})
            check(413, **post, replace={"CONTENT_LENGTH": "-1"})
            check(413, **post, replace={"CONTENT_LENGTH": str(64 * 1024 + 1)})
            check(413, **post, replace={"CONTENT_LENGTH": "9" * 24})
            check(400, body=b"x")
            check(400, method="POST", query="op=settings")
            _, body = check(200, method="POST", query="op=settings", body=b" " * (64 * 1024))
            assert body == b'{"size":65536}'
            for operation in ["person_upload", "person_reference_primary", "person_reference_delete", "group_save", "group_delete"]:
                check(200, method="POST", query="op=" + operation, body=b"{}", replace=missing_metadata)
                check(403, method="POST", query="op=" + operation, body=b"{}", replace={"HTTP_X_FACELAB_CSRF": None})
                check(405, query="op=" + operation)
            _, body = check(200, method="POST", query="op=person_upload", body=b" " * (128 * 1024))
            assert body == b'{"size":131072}'
            check(413, method="POST", query="op=person_upload", body=b"{}",
                  replace={"CONTENT_LENGTH": str(3 * 1024 * 1024 + 1)})
            _, body = check(200, method="POST", query="op=gallery_import", body=b" " * (128 * 1024))
            assert body == b'{"size":131072}'
            check(413, method="POST", query="op=gallery_import", body=b"{}",
                  replace={"CONTENT_LENGTH": str(64 * 1024 * 1024 + 1)})
            # Two independently running applications must not accept each
            # other's write tokens, even with identical browser metadata.
            other = Fixture(executable, Path(directory) / "other.sock")
            try:
                other_token = other.session()
                assert other_token != first_token
                passed += 1
                check(403, **post, replace={"HTTP_X_FACELAB_CSRF": other_token})
                assert other.request(method="POST", query="op=settings", body=b"{}",
                                     replace={"HTTP_X_FACELAB_CSRF": first_token})[0] == 403
                assert other.mutations() == 0
                passed += 1
                assert other.stop() < 1500
            finally:
                other.abort()
            # Restart the same HttpApi instance. Token rotation must happen at
            # start(), not merely in its constructor or the fixture process.
            fixture.restart()
            new_token = fixture.session()
            assert new_token != first_token
            passed += 1
            check(403, **post, replace={"HTTP_X_FACELAB_CSRF": first_token})
            check(200, **post, replace=missing_metadata)
            assert fixture.stop() < 1500, "Idle stop must wake a blocking accept promptly"
            passed += 1
        finally:
            fixture.abort()

        # A client stalls after headers, while FCGX_GetStr waits for its JSON.
        # Stopping must complete despite the unfinished request.
        fixture = Fixture(executable, path)
        reopened_token = fixture.session()
        assert reopened_token not in (first_token, new_token), "A fresh process must generate a new token"
        passed += 1
        partial = fixture.connect({"REQUEST_METHOD": "POST", "QUERY_STRING": "op=settings",
                                   "CONTENT_LENGTH": "123", "CONTENT_TYPE": "application/json",
                                   "HTTP_X_FACELAB_REQUEST": "1",
                                   "HTTP_X_FACELAB_CSRF": reopened_token})
        try:
            time.sleep(0.05)
            assert fixture.stop() < 7500, "A stalled body must not block application shutdown"
            passed += 1
        finally:
            partial.close()
            fixture.abort()

        # The connection must be cancellable before FCGX_Accept_r returns: a
        # peer may stop partway through FCGI_PARAMS, or send no header at all.
        for phase in ["before_header", "partial_params"]:
            fixture = Fixture(executable, path)
            partial = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            partial.settimeout(8)
            partial.connect(str(path))
            if phase == "partial_params":
                partial.sendall(record(1, struct.pack("!HB5x", 1, 0)))
                partial.sendall(record(4, b"x" * 100)[:11])
            try:
                time.sleep(0.05)
                assert fixture.stop() < 1500, f"Shutdown must cancel {phase} without a metadata timeout"
                passed += 1
            finally:
                partial.close()
                fixture.abort()

        # Keep-alive must preserve cancellation ownership across requests and
        # while waiting for the next request on the already accepted socket.
        fixture = Fixture(executable, path)
        values = {"REQUEST_METHOD": "GET", "QUERY_STRING": "op=state", "CONTENT_LENGTH": "0"}
        persistent = fixture.connect(values, keep_connection=True)
        try:
            # Force the end-of-input record to arrive after PARAMS. If it
            # gets mistaken for the next BEGIN_REQUEST, request two fails.
            time.sleep(0.05)
            persistent.sendall(record(5))
            assert receive_response(persistent).startswith(b"Status: 200 OK\r\n")
            for query in ("op=session", "op=history&limit=10&offset=0", "op=state"):
                persistent.sendall(record(1, struct.pack("!HB5x", 1, 1)))
                persistent.sendall(record(4, encode_params({**values, "QUERY_STRING": query})))
                persistent.sendall(record(4))
                time.sleep(0.02)
                persistent.sendall(record(5))
                assert receive_response(persistent).startswith(b"Status: 200 OK\r\n")
                passed += 1
            assert fixture.stop() < 1500, "An idle persistent connection must remain cancellable"
            passed += 1
        finally:
            persistent.close()
            fixture.abort()

        def starts_and_serves() -> None:
            # Exercise the real listener and protocol after replacing an entry;
            # successful start alone does not prove Apache could send a request.
            candidate = Fixture(executable, path)
            try:
                current = path.lstat()
                assert stat.S_ISSOCK(current.st_mode)
                assert current.st_uid == os.geteuid()
                assert candidate.request()[0] == 200
                assert candidate.stop() < 1500
            finally:
                candidate.abort()

        # AXIS supplies the runtime pathname. It may already have an empty
        # placeholder, rather than a socket owned by the application process.
        path.touch()
        starts_and_serves()
        passed += 1

        # Closing a bound Unix socket leaves its filesystem entry behind. A
        # subsequent app start must replace that stale entry and accept traffic.
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as stale:
            stale.bind(str(path))
        starts_and_serves()
        passed += 1

        # Replacement unlinks a symlink itself, without following the target.
        target = Path(directory) / "preserved-target.txt"
        target.write_text("keep this target unchanged", encoding="utf-8")
        target_before = target.stat()
        path.symlink_to(target)
        starts_and_serves()
        target_after = target.stat()
        assert target.read_text(encoding="utf-8") == "keep this target unchanged"
        assert (target_after.st_dev, target_after.st_ino, target_after.st_mode) == (
            target_before.st_dev, target_before.st_ino, target_before.st_mode)
        passed += 1

        # A killed app cannot run its cleanup. A fresh instance must recover
        # from the actual socket left by the previous application process.
        crashed = Fixture(executable, path)
        try:
            assert crashed.request()[0] == 200
        finally:
            crashed.abort()
        assert stat.S_ISSOCK(path.lstat().st_mode)
        starts_and_serves()
        passed += 1

        # A newer owner may replace the pathname while this listener still
        # exists. Cleanup must compare the created inode, not just socket type
        # or UID, and must leave the replacement socket intact.
        fixture = Fixture(executable, path)
        previous_path = Path(directory) / "previous-listener.sock"
        try:
            assert fixture.request()[0] == 200
            path.rename(previous_path)
            with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as replacement:
                replacement.bind(str(path))
                replacement_before = path.lstat()
                assert fixture.stop(expect_path_removed=False) < 1500
                replacement_after = path.lstat()
                assert stat.S_ISSOCK(replacement_after.st_mode)
                assert (replacement_after.st_dev, replacement_after.st_ino) == (
                    replacement_before.st_dev, replacement_before.st_ino)
            path.unlink()
            previous_path.unlink()
            passed += 1
        finally:
            fixture.abort()

        # A privileged launcher can leave a socket with a different UID. The
        # app still owns its parent directory and can replace the entry. CI has
        # passwordless sudo; host runs without it explicitly report a skip.
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as stale:
            stale.bind(str(path))
        sudo = shutil.which("sudo")
        foreign_uid = 65534 if os.geteuid() != 65534 else 65533
        ownership = None
        if sudo:
            ownership = subprocess.run(
                [sudo, "-n", "chown", str(foreign_uid), "--", str(path)],
                capture_output=True, text=True, timeout=5,
            )
        if ownership is not None and ownership.returncode == 0:
            assert path.lstat().st_uid == foreign_uid
            starts_and_serves()
            passed += 1
        else:
            print("SKIPPED foreign-owned socket: passwordless sudo chown is unavailable")
            path.unlink()
            skipped += 1

        # A nonempty file is not a disposable runtime placeholder.
        path.write_text("do not remove", encoding="utf-8")
        result = subprocess.run([executable], env=dict(os.environ, FCGI_SOCKET_NAME=str(path)),
                                capture_output=True, text=True, timeout=5)
        assert result.returncode == 1 and path.read_text() == "do not remove"
        passed += 1
        path.unlink()

        # Invalid runtime path types must fail without altering the object.
        path.mkdir()
        sentinel = path / "preserved.txt"
        sentinel.write_text("keep directory contents", encoding="utf-8")
        result = subprocess.run([executable], env=dict(os.environ, FCGI_SOCKET_NAME=str(path)),
                                capture_output=True, text=True, timeout=5)
        assert result.returncode == 1 and sentinel.read_text() == "keep directory contents"
        passed += 1
        sentinel.unlink()
        path.rmdir()

        os.mkfifo(path, 0o600)
        result = subprocess.run([executable], env=dict(os.environ, FCGI_SOCKET_NAME=str(path)),
                                capture_output=True, text=True, timeout=5)
        assert result.returncode == 1 and stat.S_ISFIFO(path.lstat().st_mode)
        passed += 1
        path.unlink()

    print(f"Passed {passed} FastCGI transport checks; skipped {skipped}")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit("Usage: test_http_api_transport.py /absolute/path/to/http_api_fixture")
    run(str(Path(sys.argv[1]).resolve()))
