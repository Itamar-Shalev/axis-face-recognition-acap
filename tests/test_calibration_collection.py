"""Check local scene collection without a camera, credentials or real faces."""

import argparse
import io
import json
from pathlib import Path
import ssl
import sys
import tempfile
import unittest
from unittest import mock
import urllib.error
import urllib.request

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import collect_calibration as collection


def jpeg(index=1, width=1280, height=720):
    def segment(marker, data):
        return b"\xff" + bytes([marker]) + (len(data) + 2).to_bytes(2, "big") + data
    # Synthetic header fixture, not a photo. Production preparation decodes files.
    return (b"\xff\xd8" + segment(0xE0, str(index).encode())
            + segment(0xC0, b"\x08" + height.to_bytes(2, "big") + width.to_bytes(2, "big")
                      + b"\x03\x01\x11\x00\x02\x11\x00\x03\x11\x00")
            + segment(0xDA, b"\x03\x01\x00\x02\x11\x03\x11\x00\x3f\x00")
            + b"\x01\x02\x03\xff\xd9")


class Response(io.BytesIO):
    def __init__(self, data, url="https://camera.example/local/face_recognition/api.cgi?op=state", content_type="application/json", headers=None):
        super().__init__(data)
        self.status, self.url = 200, url
        self.headers = {"Content-Type": content_type, **(headers or {})}

    def geturl(self):
        return self.url


class FakeClock:
    def __init__(self):
        self.value = 0

    def now(self):
        return self.value

    def sleep(self, seconds):
        self.value += seconds


class FakeCamera:
    def __init__(self, frames=None):
        self.sequence = 0
        self.frames = frames
        self.calls = []

    def state(self):
        self.sequence += 1
        self.calls.append("state")
        return {"status": {"running": True, "frame_seq": self.sequence, "frame_age_seconds": 0.1}}

    def frame(self, sequence):
        self.calls.append(("frame", sequence))
        return self.frames(sequence) if self.frames else jpeg(sequence)


class CalibrationTests(unittest.TestCase):
    def test_camera_requires_one_https_origin_without_credentials(self):
        self.assertEqual(collection.camera_origin("https://192.0.2.23/"), "https://192.0.2.23")
        self.assertEqual(collection.camera_origin("https://CAMERA.example:443"), "https://camera.example")
        self.assertEqual(collection.camera_origin("https://[::1]:8443"), "https://[::1]:8443")
        for value in ("http://camera", "camera", "https://user:password@camera", "https://camera/app",
                      "https://camera?key=secret", "https://camera#fragment", "https://camera:0",
                      "https://camera:99999", "https://camera\n", "https://camera\\@evil"):
            with self.subTest(value=value), self.assertRaises(argparse.ArgumentTypeError):
                collection.camera_origin(value)

    def test_redirects_are_blocked_before_credentials_can_be_forwarded(self):
        handler = collection.NoRedirects()
        request = urllib.request.Request("https://camera.example/local/face_recognition/api.cgi?op=state")
        request.add_header("Authorization", "Digest private-value")
        for destination in ("https://evil.example/", "http://camera.example/", "https://camera.example/elsewhere"):
            with self.subTest(destination=destination), self.assertRaises(collection.CameraError) as caught:
                handler.redirect_request(request, None, 302, "Found", {}, destination)
            self.assertEqual(caught.exception.code, "redirect_blocked")
            self.assertNotIn("private-value", str(caught.exception))

    def test_authentication_is_scoped_and_tls_verifies_by_default(self):
        for username in ("", "user:password", "user\n", "x" * 129):
            with self.subTest(username=username), self.assertRaises(ValueError):
                collection.CameraClient("https://camera.example", username, "private-value")
        with mock.patch.object(urllib.request, "build_opener") as build:
            collection.CameraClient("https://camera.example", "test-user", "private-value")
        handlers = build.call_args.args
        digest = next(item for item in handlers if isinstance(item, urllib.request.HTTPDigestAuthHandler))
        basic = next(item for item in handlers if isinstance(item, urllib.request.HTTPBasicAuthHandler))
        tls = next(item for item in handlers if isinstance(item, urllib.request.HTTPSHandler))
        proxy = next(item for item in handlers if isinstance(item, urllib.request.ProxyHandler))
        self.assertEqual(proxy.proxies, {})
        self.assertEqual(tls._context.verify_mode, ssl.CERT_REQUIRED)
        self.assertTrue(tls._context.check_hostname)
        for handler in (digest, basic):
            self.assertEqual(handler.passwd.find_user_password(None, "https://camera.example/local/face_recognition/api.cgi"), ("test-user", "private-value"))
            self.assertEqual(handler.passwd.find_user_password(None, "https://elsewhere.example/"), (None, None))
            self.assertEqual(handler.passwd.find_user_password(None, "https://camera.example/axis-cgi/"), (None, None))
        with mock.patch.object(urllib.request, "build_opener") as build:
            collection.CameraClient("https://camera.example", "test-user", "private-value", insecure=True)
        tls = next(item for item in build.call_args.args if isinstance(item, urllib.request.HTTPSHandler))
        self.assertEqual(tls._context.verify_mode, ssl.CERT_NONE)
        self.assertFalse(tls._context.check_hostname)

    def test_only_state_and_current_frame_get_requests_are_available(self):
        client = collection.CameraClient("https://camera.example", "test", "private-value")
        calls = []
        def opened(request, timeout):
            calls.append((request.full_url, request.get_method(), timeout, request.headers))
            return Response(jpeg(), request.full_url, "image/jpeg") if "op=frame" in request.full_url else Response(b'{"status":{}}', request.full_url)
        client.opener = mock.Mock(open=opened)
        self.assertEqual(client.state(), {"status": {}})
        self.assertEqual(client.frame(42), jpeg())
        self.assertEqual(calls[0][0], "https://camera.example/local/face_recognition/api.cgi?op=state")
        self.assertEqual(calls[1][0], "https://camera.example/local/face_recognition/api.cgi?op=frame&seq=42")
        for _, method, timeout, headers in calls:
            self.assertEqual(method, "GET")
            self.assertEqual(timeout, 10)
            self.assertNotIn("Authorization", headers, "Authentication is challenge-based, not a preemptive credential header")
        for operation in ("gallery", "person_delete", "settings", "https://other.example"):
            with self.assertRaises(ValueError):
                client._get(operation)
        for seq in (True, -1, 0, 1 << 64, "42"):
            with self.assertRaises(ValueError):
                client.frame(seq)

    def test_response_bounds_content_type_and_origin_are_checked(self):
        client = collection.CameraClient("https://camera.example", "test", "private-value")
        for response in (Response(b"x", content_type="text/html"), Response(b"x", url="https://elsewhere.example/")):
            client.opener = mock.Mock(open=mock.Mock(return_value=response))
            with self.assertRaises(collection.CameraError):
                client.state()
        for headers in ({"Content-Length": "999999999999999999999"}, {"Content-Length": "-1"}, {"Content-Length": "invalid"}, {"Content-Encoding": "gzip"}):
            with self.subTest(headers=headers), self.assertRaises(collection.CameraError):
                collection.read_bounded(Response(b"abc", headers=headers), 10, 1)
        with self.assertRaises(collection.CameraError) as caught:
            collection.read_bounded(Response(b"123456"), 5, 1)
        self.assertEqual(caught.exception.code, "response_size")
        with self.assertRaises(collection.CameraError) as caught:
            collection.read_bounded(Response(b"123", headers={"Content-Length": "5"}), 10, 1)
        self.assertEqual(caught.exception.code, "response_truncated")

    def test_authentication_and_certificate_errors_do_not_echo_body_or_secrets(self):
        client = collection.CameraClient("https://camera.example", "test", "private-value")
        errors = [urllib.error.HTTPError("https://camera.example", 401, "private-value", {}, io.BytesIO(b"private-value")),
                  urllib.error.HTTPError("https://camera.example", 403, "private-value", {}, io.BytesIO(b"private-value")),
                  urllib.error.URLError(ssl.SSLCertVerificationError(1, "private-value"))]
        for error in errors:
            client.opener = mock.Mock(open=mock.Mock(side_effect=error))
            with self.assertRaises(collection.CameraError) as caught:
                client.state()
            self.assertNotIn("private-value", str(caught.exception))
            self.assertFalse(caught.exception.retryable)

    def test_jpeg_validation_bounds_dimensions_and_rejects_truncation(self):
        self.assertEqual(collection.jpeg_dimensions(jpeg()), (1280, 720))
        for data in (b"not JPEG", jpeg()[:-2], jpeg(width=64), jpeg(height=3000), b"\xff\xd8\xff\xda\x00\x02\xff\xd9", jpeg() + b"x", b"x" * (collection.MAX_JPEG_BYTES + 1)):
            with self.subTest(size=len(data)), self.assertRaises(collection.CameraError):
                collection.jpeg_dimensions(data)

    def test_stale_or_invalid_frame_sequences_are_never_requested(self):
        for value in ({}, {"status": {"running": False, "frame_seq": 2, "frame_age_seconds": 0}},
                      {"status": {"running": True, "frame_seq": True, "frame_age_seconds": 0}},
                      {"status": {"running": True, "frame_seq": 2, "frame_age_seconds": float("nan")}},
                      {"status": {"running": True, "frame_seq": 2, "frame_age_seconds": 8}}):
            self.assertIsNone(collection.frame_sequence(value))

    def test_on_demand_sequence_is_bounded_and_fresh(self):
        state = {"status": {"running": True, "frame_seq": 81, "frame_age_seconds": 0, "preview": None}}
        self.assertEqual(collection.frame_sequence(state), 81)
        for seq, age, valid in [(80, .1, True), (82, 0, False), (True, 0, False),
                                (78, 3, False), (78, -1, False), (75, float("nan"), False)]:
            state["status"]["preview"] = {"frame_seq": seq, "frame_age_seconds": age}
            self.assertEqual(collection.frame_sequence(state), seq if valid else None)
        for bad in (0, False, "", [], {}):
            state["status"]["preview"] = bad
            self.assertIsNone(collection.frame_sequence(state))

    def test_cold_encoder_retries_before_long_interval(self):
        class LeasedCamera(FakeCamera):
            def state(self):
                state = super().state()
                state["status"]["preview"] = ({"frame_seq": self.sequence - 1, "frame_age_seconds": .1}
                                               if self.sequence % 2 == 0 else None)
                return state

            def frame(self, sequence):
                if self.sequence % 2:
                    raise collection.CameraError("frame_expired", "warming", retryable=True)
                return jpeg(sequence)

        with tempfile.TemporaryDirectory() as temporary:
            output = collection.prepare_output(Path(temporary) / "scenes")
            clock = FakeClock()
            report = collection.collect(LeasedCamera(), output, count=100, sleep=clock.sleep, clock=clock.now,
                                        interval=10, max_seconds=1100, progress=lambda _: None)
            self.assertEqual(report["expired_frames_skipped"], 100)
            self.assertEqual(report["saved_count"], 100)
            self.assertEqual(clock.now(), 1015)

    def test_collection_deduplicates_and_writes_only_private_images_and_aggregate_report(self):
        with tempfile.TemporaryDirectory() as temporary:
            output = collection.prepare_output(Path(temporary) / "scenes")
            camera = FakeCamera(lambda seq: jpeg(max(1, seq - 1)))
            clock, messages = FakeClock(), []
            report = collection.collect(camera, output, count=100, sleep=clock.sleep, clock=clock.now, progress=messages.append)
            self.assertTrue(report["completed"])
            self.assertEqual(report["saved_count"], 100)
            self.assertEqual(report["duplicates_skipped"], 1)
            self.assertEqual(report["attempts"], 101)
            self.assertEqual(len(list(output.glob("*.jpg"))), 100)
            self.assertEqual((output / "scene_0001.jpg").read_bytes(), jpeg(1))
            self.assertEqual((output / "scene_0100.jpg").read_bytes(), jpeg(100))
            saved_report = json.loads((output / "collection_report.json").read_text())
            self.assertEqual(saved_report, report)
            report_text = json.dumps(saved_report)
            for private_value in ("scene_0001", "camera.example", "private-value", "test-user"):
                self.assertNotIn(private_value, report_text)
            self.assertFalse(saved_report["uploaded"])

    def test_five_connection_failures_stop_with_partial_collection_report(self):
        with tempfile.TemporaryDirectory() as temporary:
            output = collection.prepare_output(Path(temporary) / "scenes")
            camera = FakeCamera()
            camera.state = mock.Mock(side_effect=collection.CameraError("connection", "Temporary.", retryable=True))
            clock = FakeClock()
            with self.assertRaises(collection.CameraError) as caught:
                collection.collect(camera, output, count=100, sleep=clock.sleep, clock=clock.now, progress=lambda _: None)
            self.assertEqual(caught.exception.code, "repeated_connection_failure")
            report = json.loads((output / "collection_report.json").read_text())
            self.assertFalse(report["completed"])
            self.assertEqual(report["transient_errors"], 5)
            self.assertEqual(list(output.glob("*.jpg")), [])

    def test_repeated_identical_frames_stop_at_deadline_without_overwriting(self):
        with tempfile.TemporaryDirectory() as temporary:
            output = collection.prepare_output(Path(temporary) / "scenes")
            clock = FakeClock()
            with self.assertRaises(collection.CameraError) as caught:
                collection.collect(FakeCamera(lambda _: jpeg()), output, count=100, max_seconds=30, sleep=clock.sleep, clock=clock.now, progress=lambda _: None)
            self.assertEqual(caught.exception.code, "collection_limit")
            self.assertEqual(len(list(output.glob("*.jpg"))), 1)
            with self.assertRaises(ValueError):
                collection.prepare_output(output)
            with self.assertRaises(ValueError):
                collection.save_private(output / "scene_0001.jpg", b"overwrite")
            self.assertEqual((output / "scene_0001.jpg").read_bytes(), jpeg())

    def test_sources_and_other_git_projects_reject_nonprivate_output(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary) / "repo"
            (root / ".git").mkdir(parents=True)
            with self.assertRaises(ValueError):
                collection.prepare_output(root / "calibration")
            self.assertEqual(collection.prepare_output(root / "private" / "calibration"), root / "private" / "calibration")


if __name__ == "__main__":
    unittest.main()
