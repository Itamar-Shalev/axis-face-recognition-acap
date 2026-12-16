#!/usr/bin/env python3
"""Collect private full-scene JPEGs from a running Face Recognition Lab camera.

Uses the existing read-only state/frame API and Basic or Digest over HTTPS.
The password is prompted locally and is never saved or accepted as an argument.
Images stay in the selected private folder. Nothing is uploaded by this script.
The script checks JPEG dimensions and size; model preparation decodes the images.
"""

from __future__ import annotations

import argparse
from collections import Counter
import getpass
import hashlib
import json
import math
import os
from pathlib import Path
import ssl
import tempfile
import time
from typing import Callable
import urllib.error
import urllib.parse
import urllib.request

PROJECT_ROOT = Path(__file__).resolve().parents[1]
API_PATH = "/local/face_recognition/api.cgi"
MAX_JSON_BYTES = 4 * 1024 * 1024
MAX_JPEG_BYTES = 2 * 1024 * 1024
MAX_FRAME_SEQUENCE = (1 << 64) - 1


class CameraError(RuntimeError):
    """Safe user-facing failure without response bodies or credentials."""

    def __init__(self, code: str, message: str, *, retryable: bool = False):
        super().__init__(message)
        self.code = code
        self.retryable = retryable


def camera_origin(value: str) -> str:
    """Accept one explicit HTTPS origin, never URL credentials or a route."""
    try:
        parsed = urllib.parse.urlsplit(value)
        if (parsed.scheme != "https" or not parsed.hostname or parsed.username is not None
                or parsed.password is not None or parsed.path not in ("", "/")
                or parsed.query or parsed.fragment or any(ch.isspace() for ch in value)
                or "\\" in value or parsed.port == 0):
            raise ValueError
        # Accessing port also validates syntax and range in urllib.parse.
        port = parsed.port
        host = parsed.hostname
        if any(ord(ch) < 33 or ord(ch) > 126 for ch in host):
            raise ValueError
        authority = "[" + host + "]" if ":" in host else host
        if port is not None and port != 443:
            authority += ":" + str(port)
        return "https://" + authority
    except ValueError:
        raise argparse.ArgumentTypeError(
            "Use an HTTPS camera origin, for example https://192.0.2.23, without a path or credentials."
        ) from None


class NoRedirects(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        # Even a same-origin redirect is unnecessary for the fixed API routes.
        # Reject before urllib can forward an authenticated request elsewhere.
        raise CameraError("redirect_blocked", "The camera redirected the API request. Use its direct HTTPS address.")


def read_bounded(response, maximum: int, timeout: float, clock: Callable[[], float] = time.monotonic) -> bytes:
    raw_length = response.headers.get("Content-Length")
    if raw_length is not None:
        if len(raw_length) > 20 or not raw_length.isascii() or not raw_length.isdecimal() or int(raw_length) > maximum:
            raise CameraError("response_size", "The camera response exceeds the permitted size.")
    encoding = response.headers.get("Content-Encoding", "identity").strip().lower()
    if encoding not in ("", "identity"):
        raise CameraError("response_encoding", "The camera returned an unsupported compressed response.")
    deadline = clock() + timeout
    chunks: list[bytes] = []
    used = 0
    read = getattr(response, "read1", response.read)
    while True:
        if clock() > deadline:
            raise CameraError("read_timeout", "The camera response timed out.", retryable=True)
        chunk = read(min(64 * 1024, maximum + 1 - used))
        if clock() > deadline:
            raise CameraError("read_timeout", "The camera response timed out.", retryable=True)
        if not chunk:
            break
        used += len(chunk)
        if used > maximum:
            raise CameraError("response_size", "The camera response exceeds the permitted size.")
        chunks.append(chunk)
    if raw_length is not None and used != int(raw_length):
        raise CameraError("response_truncated", "The camera response was incomplete.", retryable=True)
    return b"".join(chunks)


class CameraClient:
    def __init__(self, origin: str, username: str, password: str, *, insecure: bool = False,
                 ca_file: Path | None = None, timeout: float = 10):
        self.origin = camera_origin(origin)
        if not username or len(username) > 128 or ":" in username or any(ord(ch) < 32 for ch in username):
            raise ValueError("Enter a valid camera administrator username.")
        if insecure and ca_file is not None:
            raise ValueError("Choose a CA file or --insecure, not both.")
        if not math.isfinite(timeout) or not 1 <= timeout <= 30:
            raise ValueError("Request timeout must be between 1 and 30 seconds.")
        self.timeout = timeout
        context = ssl.create_default_context(cafile=str(ca_file) if ca_file else None)
        if insecure:
            context.check_hostname = False
            context.verify_mode = ssl.CERT_NONE
        passwords = urllib.request.HTTPPasswordMgrWithDefaultRealm()
        passwords.add_password(None, self.origin + "/local/face_recognition/", username, password)
        # AXIS OS 13 cameras can offer Basic-only authentication over HTTPS.
        # Both handlers wait for a challenge; credentials stay scoped to this
        # camera's app path. No environment proxy, redirect or global opener.
        self.opener = urllib.request.build_opener(
            urllib.request.ProxyHandler({}), NoRedirects(),
            urllib.request.HTTPSHandler(context=context),
            urllib.request.HTTPDigestAuthHandler(passwords),
            urllib.request.HTTPBasicAuthHandler(passwords),
        )

    def _get(self, operation: str, *, sequence: int | None = None) -> bytes:
        query: dict[str, str | int] = {"op": operation}
        if operation == "frame":
            if type(sequence) is not int or not 1 <= sequence <= MAX_FRAME_SEQUENCE:
                raise ValueError("A valid camera frame sequence is required.")
            query["seq"] = sequence
        elif operation != "state":
            raise ValueError("Only the state and frame read operations are supported.")
        url = self.origin + API_PATH + "?" + urllib.parse.urlencode(query)
        expected_type = "image/jpeg" if operation == "frame" else "application/json"
        maximum = MAX_JPEG_BYTES if operation == "frame" else MAX_JSON_BYTES
        request = urllib.request.Request(url, method="GET", headers={
            "Accept": expected_type, "Accept-Encoding": "identity", "Cache-Control": "no-store",
            "User-Agent": "FaceRecognitionLab-Calibration/1",
        })
        try:
            with self.opener.open(request, timeout=self.timeout) as response:
                if response.geturl() != url:
                    raise CameraError("redirect_blocked", "An unexpected camera response location was rejected.")
                if response.status != 200:
                    raise CameraError("http_status", "The camera did not return a successful API response.")
                content_type = response.headers.get("Content-Type", "").split(";", 1)[0].strip().lower()
                if content_type != expected_type:
                    raise CameraError("content_type", "The camera returned an unexpected content type. Check that Face Recognition Lab is running.")
                return read_bounded(response, maximum, self.timeout)
        except urllib.error.HTTPError as error:
            if error.code == 401:
                raise CameraError("authentication", "Camera authentication failed (HTTP 401). Check the camera administrator username and password. Basic and Digest over HTTPS are supported.") from None
            if error.code == 403:
                raise CameraError("authentication", "The camera denied access (HTTP 403). Check that this camera account has administrator access to Face Recognition Lab.") from None
            if error.code == 404 and operation == "frame":
                raise CameraError("frame_expired", "The analyzed frame expired before download.", retryable=True) from None
            if error.code in (408, 429, 500, 502, 503, 504):
                raise CameraError("camera_unavailable", "The camera API is temporarily unavailable.", retryable=True) from None
            raise CameraError("http_status", f"The camera API returned HTTP {error.code}. Check the app installation and direct camera address.") from None
        except (urllib.error.URLError, TimeoutError, ssl.SSLError, OSError) as error:
            reason = error.reason if isinstance(error, urllib.error.URLError) else error
            if isinstance(reason, ssl.SSLCertVerificationError):
                raise CameraError("certificate", "The camera TLS certificate could not be verified. Supply --ca-file for its certificate authority, or explicitly use --insecure for a trusted lab camera.") from None
            raise CameraError("connection", "The camera connection failed or timed out. Check connectivity and the HTTPS address.", retryable=True) from None

    def state(self) -> dict:
        try:
            value = json.loads(self._get("state"))
        except (ValueError, UnicodeError):
            raise CameraError("invalid_state", "The camera returned invalid application state.") from None
        if not isinstance(value, dict) or not isinstance(value.get("status"), dict):
            raise CameraError("invalid_state", "The camera returned invalid application state.")
        return value

    def frame(self, sequence: int) -> bytes:
        return self._get("frame", sequence=sequence)


def frame_sequence(state: dict) -> int | None:
    status = state.get("status", {})
    if not isinstance(status, dict):
        return None
    seq = status.get("frame_seq")
    age = status.get("frame_age_seconds")
    if (status.get("running") is not True or type(seq) is not int or not 1 <= seq <= MAX_FRAME_SEQUENCE
            or type(age) not in (int, float) or not 0 <= age < 5 or not math.isfinite(age)):
        return None
    # A cold request arms the on-demand encoder. Once warm, request only
    # the sequence pinned to the JPEG, even when analysis is further ahead.
    preview = status.get("preview")
    if preview is None:
        return seq
    if not isinstance(preview, dict):
        return None
    encoded = preview.get("frame_seq")
    age = preview.get("frame_age_seconds")
    if (type(encoded) is not int or not 1 <= encoded <= seq
            or type(age) not in (int, float) or not 0 <= age < 3 or not math.isfinite(age)):
        return None
    return encoded


def jpeg_dimensions(data: bytes) -> tuple[int, int]:
    """Bound header/dimensions before saving; full decoding belongs to conversion."""
    def invalid():
        raise CameraError("invalid_jpeg", "The camera did not return a bounded 8-bit JPEG scene image (320–2048 pixels per side).")
    if not 4 <= len(data) <= MAX_JPEG_BYTES or data[:2] != b"\xff\xd8" or data[-2:] != b"\xff\xd9":
        invalid()
    offset, dimensions = 2, None
    while offset + 1 < len(data):
        if data[offset] != 255:
            invalid()
        while offset < len(data) and data[offset] == 255:
            offset += 1
        if offset >= len(data):
            invalid()
        marker = data[offset]
        offset += 1
        if marker in (0, 1, 0xD8, 0xD9) or 0xD0 <= marker <= 0xD7 or offset + 2 > len(data):
            invalid()
        length = int.from_bytes(data[offset:offset + 2], "big")
        if length < 2 or length > len(data) - offset:
            invalid()
        is_sof = 0xC0 <= marker <= 0xCF and marker not in (0xC4, 0xC8, 0xCC)
        if is_sof:
            if dimensions is not None or marker not in (0xC0, 0xC1, 0xC2) or length < 8:
                invalid()
            height = int.from_bytes(data[offset + 3:offset + 5], "big")
            width = int.from_bytes(data[offset + 5:offset + 7], "big")
            components = data[offset + 7]
            if (data[offset + 2] != 8 or components not in (1, 3) or length != 8 + 3 * components
                    or not 320 <= width <= 2048 or not 320 <= height <= 2048
                    or width * height > 4 * 1024 * 1024):
                invalid()
            dimensions = (width, height)
        if marker == 0xDA:
            if dimensions is None or length < 6:
                invalid()
            return dimensions
        offset += length
    invalid()


def prepare_output(path: Path) -> Path:
    output = path.expanduser().resolve()
    # Prevent an accidental calibration folder beside public source files.
    for parent in [output, *output.parents]:
        if parent == PROJECT_ROOT or (parent / ".git").exists():
            relative = output.relative_to(parent)
            if not relative.parts or relative.parts[0] != "private":
                raise ValueError("Within a Git project, calibration output must be under its private/ folder.")
            break
    if output.exists() and (not output.is_dir() or any(output.iterdir())):
        raise ValueError("Choose a new or empty private output folder; existing files are never overwritten.")
    output.mkdir(parents=True, exist_ok=True, mode=0o700)
    return output


def save_private(path: Path, contents: bytes) -> None:
    if path.exists():
        raise ValueError("An output file already exists; it was not overwritten.")
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(prefix=".calibration-", suffix=".tmp", dir=path.parent, delete=False) as handle:
            temporary = Path(handle.name)
            handle.write(contents)
            handle.flush()
            os.fsync(handle.fileno())
        # This folder was required to be empty and is exclusively used by this run.
        # Check again before the atomic rename; never intentionally replace data.
        if path.exists():
            raise ValueError("An output file appeared during collection; it was not overwritten.")
        temporary.replace(path)
    finally:
        if temporary is not None:
            temporary.unlink(missing_ok=True)


def collect(client: CameraClient, output: Path, *, count: int = 150, interval: float = 2,
            max_seconds: float = 1200, max_attempts: int | None = None,
            sleep: Callable[[float], None] = time.sleep, clock: Callable[[], float] = time.monotonic,
            progress: Callable[[str], None] = print) -> dict:
    if type(count) is not int or not 100 <= count <= 200:
        raise ValueError("Collect between 100 and 200 scene images.")
    if not math.isfinite(interval) or not 0.2 <= interval <= 30:
        raise ValueError("Collection interval must be between 0.2 and 30 seconds.")
    if not math.isfinite(max_seconds) or not 30 <= max_seconds <= 7200:
        raise ValueError("Collection deadline must be between 30 and 7200 seconds.")
    attempts_limit = max_attempts if max_attempts is not None else count * 5
    if type(attempts_limit) is not int or not count <= attempts_limit <= 1000:
        raise ValueError("Maximum attempts must be between the requested image count and 1000.")
    started, attempts, previous_seq, failures = clock(), 0, None, 0
    hashes: set[str] = set()
    sizes: Counter[tuple[int, int]] = Counter()
    report = {"schema_version": 1, "source": "Face Recognition Lab full-scene API frames",
              "requested_count": count, "saved_count": 0, "duplicates_skipped": 0,
              "stale_frames_skipped": 0, "expired_frames_skipped": 0, "transient_errors": 0,
              "completed": False, "failure_code": "", "uploaded": False}
    try:
        while len(hashes) < count:
            if attempts >= attempts_limit or clock() - started >= max_seconds:
                raise CameraError("collection_limit", "Collection stopped at its time or attempt limit. Partial images were kept; vary the scene and collect a new set.")
            attempts += 1
            delay, warming = interval, False
            try:
                state = client.state()
                sequence = frame_sequence(state)
                warming = sequence is not None and state["status"].get("preview", False) is None
                if sequence is None or sequence == previous_seq:
                    report["stale_frames_skipped"] += 1
                else:
                    data = client.frame(sequence)
                    size = jpeg_dimensions(data)
                    digest = hashlib.sha256(data).hexdigest()
                    previous_seq = sequence
                    if digest in hashes:
                        report["duplicates_skipped"] += 1
                    else:
                        save_private(output / f"scene_{len(hashes) + 1:04d}.jpg", data)
                        hashes.add(digest)
                        sizes[size] += 1
                        report["saved_count"] = len(hashes)
                        progress(f"Saved {len(hashes)}/{count} full-scene images locally.")
                failures = 0
            except CameraError as error:
                if not error.retryable:
                    raise
                if error.code == "frame_expired":
                    report["expired_frames_skipped"] += 1
                    if warming:
                        delay = min(interval, 0.25)
                else:
                    report["transient_errors"] += 1
                    failures += 1
                    if failures >= 5:
                        raise CameraError("repeated_connection_failure", "Collection stopped after five consecutive camera failures. Partial images were kept.") from None
                progress("Waiting for a fresh camera frame; no image saved on this attempt.")
            if len(hashes) < count:
                remaining = max_seconds - (clock() - started)
                if remaining > 0:
                    sleep(min(delay, remaining))
        report["completed"] = True
        return report
    except CameraError as error:
        report["failure_code"] = error.code
        raise
    except KeyboardInterrupt:
        report["failure_code"] = "interrupted"
        raise
    except (OSError, ValueError):
        report["failure_code"] = "local_output_error"
        raise
    finally:
        report["attempts"] = attempts
        report["elapsed_seconds"] = round(max(0, clock() - started), 2)
        report["dimensions"] = [{"width": width, "height": height, "count": amount}
                                for (width, height), amount in sorted(sizes.items())]
        # Only aggregate counters: no camera address, credentials, identities,
        # photographs, individual hashes or image filenames enter this report.
        save_private(output / "collection_report.json", (json.dumps(report, indent=2) + "\n").encode("utf-8"))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--camera", required=True, type=camera_origin, help="direct HTTPS camera origin")
    parser.add_argument("--username", default="root", help="camera administrator account (default: root)")
    parser.add_argument("--output", type=Path, default=Path("private/calibration-scenes"))
    parser.add_argument("--count", type=int, default=150, help="100–200 unique scene images (default: 150)")
    parser.add_argument("--interval", type=float, default=2, help="seconds between attempts (default: 2)")
    parser.add_argument("--timeout", type=float, default=10, help="per-request timeout in seconds (default: 10)")
    parser.add_argument("--max-seconds", type=float, default=1200, help="overall collection deadline (default: 1200)")
    trust = parser.add_mutually_exclusive_group()
    trust.add_argument("--ca-file", type=Path, help="PEM certificate authority trusted for this camera")
    trust.add_argument("--insecure", action="store_true", help="explicitly skip TLS certificate verification for a trusted lab camera")
    args = parser.parse_args()
    if not 100 <= args.count <= 200:
        parser.error("--count must be between 100 and 200")
    if not math.isfinite(args.interval) or not 0.2 <= args.interval <= 30:
        parser.error("--interval must be between 0.2 and 30")
    if not math.isfinite(args.timeout) or not 1 <= args.timeout <= 30:
        parser.error("--timeout must be between 1 and 30")
    if not math.isfinite(args.max_seconds) or not 30 <= args.max_seconds <= 7200:
        parser.error("--max-seconds must be between 30 and 7200")
    try:
        output = prepare_output(args.output)
        print("Keep Face Recognition Lab running with CPU or Auto analysis while collecting.")
        print("Vary lighting, distance, face positions and backgrounds; include empty scenes and multiple faces.")
        print("Duplicate JPEG bytes are skipped. Distinct images alone do not guarantee representative calibration.")
        print("Images are saved privately on this computer. They are not uploaded or added to GitHub.")
        if args.insecure:
            print("TLS certificate verification is disabled for this explicitly selected lab camera.")
        password = getpass.getpass("Camera administrator password (not saved): ")
        client = CameraClient(args.camera, args.username, password, insecure=args.insecure,
                              ca_file=args.ca_file, timeout=args.timeout)
        del password
        report = collect(client, output, count=args.count, interval=args.interval, max_seconds=args.max_seconds)
        print(f"Collection complete: {report['saved_count']} full-scene images. Review scene variety before preparing a detector candidate.")
        return 0
    except KeyboardInterrupt:
        print("\nCollection interrupted. Already saved images remain in the private output folder.")
        return 130
    except (CameraError, OSError, ValueError) as error:
        print(f"Collection failed: {error}")
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
