"""Real localhost HTTP/TLS delivery tests; no camera or external endpoint used.

Host dependencies: C++17 g++, pkg-config, libcurl development package, openssl,
and Python 3. The fixture compiles with FACE_LAB_NO_AXEVENT, which explicitly
reports native AXIS events unavailable; this does not simulate camera success.
"""
from __future__ import annotations

import http.server
import json
from pathlib import Path
import shlex
import shutil
import ssl
import subprocess
import sys
import tempfile
import threading
import unittest
import time


ROOT = Path(__file__).resolve().parents[1]


class QuietServer(http.server.ThreadingHTTPServer):
    daemon_threads = True

    def handle_error(self, request, client_address):
        # A verification failure aborts TLS before an HTTP request is sent.
        if isinstance(sys.exc_info()[1], (BrokenPipeError, ConnectionResetError, ssl.SSLError)):
            return
        super().handle_error(request, client_address)


class EventDeliveryTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        for tool in ("g++", "pkg-config", "openssl"):
            if not shutil.which(tool):
                raise unittest.SkipTest(f"Event integration tests require {tool}.")
        flags = subprocess.run(["pkg-config", "--cflags", "--libs", "libcurl"],
                               capture_output=True, text=True)
        if flags.returncode:
            raise unittest.SkipTest("Event integration tests require libcurl development headers.")
        cls.temp = tempfile.TemporaryDirectory(prefix="face-lab-events-")
        cls.addClassCleanup(cls.temp.cleanup)
        cls.binary = Path(cls.temp.name) / "event_dispatch_test"
        command = ["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                   "-DFACE_LAB_NO_AXEVENT", f"-I{ROOT / 'app'}",
                   str(ROOT / "app/event_dispatch.cpp"), str(ROOT / "tests/test_event_dispatch.cpp"),
                   *shlex.split(flags.stdout), "-pthread", "-o", str(cls.binary)]
        result = subprocess.run(command, capture_output=True, text=True, timeout=90)
        if result.returncode:
            raise RuntimeError(f"Event fixture compilation failed:\n{result.stderr}")

    def run_client(self, *arguments):
        result = subprocess.run([str(self.binary), *arguments],
                                capture_output=True, text=True, timeout=25)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_http_results_bounds_and_reconfiguration(self):
        received = []
        errors = []

        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def do_POST(self):
                try:
                    payload = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
                    assert payload["score_semantics"]["calibrated_probability"] is False
                    assert "image" not in payload and "embedding" not in payload
                    assert self.headers["Authorization"] == "Bearer Secret-Bearer-For-Test-Only"
                    assert self.headers["Idempotency-Key"] == payload["event_id"]
                    received.append((self.path, payload["event_id"]))
                except Exception as error:
                    errors.append(repr(error))
                    self.send_error(400)
                    return
                if self.path == "/slow":
                    time.sleep(1.5)
                code = {"/error": 503, "/redirect": 302, "/ok": 204}.get(self.path, 200)
                try:
                    self.send_response(code)
                    if self.path == "/redirect":
                        self.send_header("Location", "/redirect-target")
                    self.end_headers()
                    if self.path == "/oversize":
                        self.wfile.write(b"x" * (70 * 1024))
                    elif self.path == "/error":
                        self.wfile.write(b"secret-private-receiver-error")
                except (BrokenPipeError, ConnectionResetError):
                    pass

        with QuietServer(("127.0.0.1", 0), Handler) as server:
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            try:
                self.run_client("http", f"http://127.0.0.1:{server.server_port}")
            finally:
                server.shutdown()
                thread.join(timeout=2)
        self.assertFalse(errors, errors)
        self.assertNotIn("/redirect-target", [path for path, _ in received])
        forbidden = {"axis-only", "queue-1", "queue-2", "queue-3", "queue-overflow"}
        self.assertFalse(forbidden.intersection(event_id for _, event_id in received))

    def test_rules_retry_redaction_and_nonretryable_failures(self):
        received = []

        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def do_POST(self):
                payload = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
                received.append((self.path, payload, self.headers["Idempotency-Key"]))
                status = 403 if self.path == "/denied" else 503 if len(received) == 1 else 204
                self.send_response(status)
                self.end_headers()

        with QuietServer(("127.0.0.1", 0), Handler) as server:
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            try:
                self.run_client("rules", f"http://127.0.0.1:{server.server_port}")
            finally:
                server.shutdown()
                thread.join(timeout=2)
        self.assertEqual([r[0] for r in received], ["/transient", "/transient", "/denied"])
        self.assertEqual(received[0], received[1])
        _, event, key = received[0]
        self.assertEqual(event["event_id"], key)
        self.assertTrue(event["known"] and event["identity_redacted"])
        self.assertEqual(event["group_ids"], [])
        for field in ("person_id", "person_name", "capture_id"):
            self.assertEqual(event[field], "")
        self.assertEqual((event["quality"], event["face_count"], event["zone_id"]), (55, 1, "entry"))

    def test_tls_chain_and_hostname_verification(self):
        received = []
        cert = Path(self.temp.name) / "localhost.crt"
        key = Path(self.temp.name) / "localhost.key"
        generated = subprocess.run([
            "openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
            "-keyout", str(key), "-out", str(cert), "-days", "1",
            "-subj", "/CN=localhost", "-addext", "subjectAltName=DNS:localhost",
        ], capture_output=True, text=True, timeout=15)
        self.assertEqual(generated.returncode, 0, "Could not generate the temporary TLS test certificate.")

        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def do_POST(self):
                payload = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
                received.append((payload["event_id"], self.path, self.headers.get("Authorization")))
                self.send_response(403 if self.path == "/denied" else 204)
                self.end_headers()

        with QuietServer(("127.0.0.1", 0), Handler) as server:
            context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            context.load_cert_chain(str(cert), str(key))
            server.socket = context.wrap_socket(server.socket, server_side=True)
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            try:
                self.run_client("tls", f"https://localhost:{server.server_port}/", str(cert))
            finally:
                server.shutdown()
                thread.join(timeout=2)
        self.assertEqual(received, [("trusted", "/", None), ("mirrored", "/", "Bearer primary-only"),
                                    ("mirrored", "/mirror", None), ("partial", "/", "Bearer primary-only"),
                                    ("partial", "/denied", None)])


if __name__ == "__main__":
    unittest.main()
