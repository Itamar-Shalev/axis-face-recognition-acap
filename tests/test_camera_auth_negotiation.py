"""Exercise urllib's real authentication/redirect chain without network access.

Only the HTTPS transport is replaced. The production password manager, Basic
and Digest challenge handlers, error processing, and redirect policy all run.
Fixtures contain synthetic credentials and JSON, never camera data.
"""

import base64
from email.message import Message
import hashlib
from http import HTTPStatus
import io
from pathlib import Path
import sys
import unittest
import urllib.error
import urllib.request
import urllib.response

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import collect_calibration as collection


ORIGIN = "https://camera.example"
STATE_URL = ORIGIN + "/local/face_recognition/api.cgi?op=state"
USERNAME = "test-admin"
PASSWORD = "synthetic-password"
BASIC = "Basic " + base64.b64encode(f"{USERNAME}:{PASSWORD}".encode()).decode()
STATE = b'{"status":{"running":true,"frame_seq":42,"frame_age_seconds":0.1}}'


class HTTPSFixture(urllib.request.BaseHandler):
    # Run instead of the socket transport, below the actual auth/error handlers.
    handler_order = 100

    def __init__(self, reply):
        self.reply = reply
        self.requests = []

    def https_open(self, request):
        self.requests.append({"url": request.full_url,
                              "method": request.get_method(),
                              "authorization": request.get_header("Authorization")})
        code, fields, body = self.reply(request)
        headers = Message()
        for name, value in fields.items():
            headers[name] = value
        response = urllib.response.addinfourl(io.BytesIO(body), headers,
                                             request.full_url, code)
        response.msg = HTTPStatus(code).phrase
        return response


def challenge(scheme="Basic", **extra):
    value = 'Basic realm="AXIS_SYNTHETIC"' if scheme == "Basic" else (
        'Digest realm="AXIS_SYNTHETIC", nonce="synthetic-nonce", '
        'algorithm=MD5, qop="auth"')
    return 401, {"WWW-Authenticate": value, **extra}, b"private-camera-response"


def client_with(reply, password=PASSWORD):
    client = collection.CameraClient(ORIGIN, USERNAME, password)
    transport = HTTPSFixture(reply)
    client.opener.add_handler(transport)
    return client, transport


class CameraAuthNegotiationTests(unittest.TestCase):
    def test_basic_challenge_authenticates_state_and_frame(self):
        frame = b"synthetic-frame-bytes"

        def reply(request):
            if request.get_header("Authorization") != BASIC:
                return challenge()
            if "op=frame" in request.full_url:
                return 200, {"Content-Type": "image/jpeg"}, frame
            return 200, {"Content-Type": "application/json"}, STATE

        client, transport = client_with(reply)
        self.assertEqual(client.state()["status"]["frame_seq"], 42)
        self.assertEqual(client.frame(42), frame)
        self.assertEqual([item["authorization"] for item in transport.requests],
                         [None, BASIC, None, BASIC])
        self.assertEqual([item["url"] for item in transport.requests],
                         [STATE_URL, STATE_URL,
                          ORIGIN + "/local/face_recognition/api.cgi?op=frame&seq=42",
                          ORIGIN + "/local/face_recognition/api.cgi?op=frame&seq=42"])
        self.assertTrue(all(item["method"] == "GET" for item in transport.requests))

    def test_wrong_basic_password_stops_without_echoing_secrets(self):
        client, transport = client_with(lambda _: challenge(), password="wrong-private-password")
        with self.assertRaises(collection.CameraError) as caught:
            client.state()
        self.assertEqual(caught.exception.code, "authentication")
        self.assertFalse(caught.exception.retryable)
        self.assertEqual(len(transport.requests), 2)
        self.assertIsNone(transport.requests[0]["authorization"])
        self.assertTrue(transport.requests[1]["authorization"].startswith("Basic "))
        for secret in ("wrong-private-password", "private-camera-response", USERNAME):
            self.assertNotIn(secret, str(caught.exception))

    def test_digest_challenge_still_authenticates(self):
        def md5(value):
            return hashlib.md5(value.encode(), usedforsecurity=False).hexdigest()

        def reply(request):
            authorization = request.get_header("Authorization")
            if authorization is None:
                return challenge("Digest")
            self.assertTrue(authorization.startswith("Digest "))
            fields = urllib.request.parse_keqv_list(
                urllib.request.parse_http_list(authorization.removeprefix("Digest ")))
            self.assertEqual(fields["username"], USERNAME)
            self.assertEqual(fields["realm"], "AXIS_SYNTHETIC")
            self.assertEqual(fields["nonce"], "synthetic-nonce")
            self.assertEqual(fields["uri"], request.selector)
            self.assertEqual(fields["qop"], "auth")
            ha1 = md5(f"{USERNAME}:AXIS_SYNTHETIC:{PASSWORD}")
            ha2 = md5(f"GET:{request.selector}")
            expected = md5(f"{ha1}:synthetic-nonce:{fields['nc']}:{fields['cnonce']}:auth:{ha2}")
            self.assertEqual(fields["response"], expected)
            return 200, {"Content-Type": "application/json"}, STATE

        client, transport = client_with(reply)
        self.assertTrue(client.state()["status"]["running"])
        self.assertEqual(len(transport.requests), 2)
        self.assertIsNone(transport.requests[0]["authorization"])

    def test_redirects_after_authentication_never_forward_credentials(self):
        for destination in ("https://elsewhere.example/collect", "http://camera.example/",
                            ORIGIN + "/elsewhere"):
            with self.subTest(destination=destination):
                def reply(request):
                    if request.get_header("Authorization") != BASIC:
                        return challenge()
                    return 302, {"Location": destination}, b""

                client, transport = client_with(reply)
                with self.assertRaises(collection.CameraError) as caught:
                    client.state()
                self.assertEqual(caught.exception.code, "redirect_blocked")
                self.assertEqual([item["url"] for item in transport.requests],
                                 [STATE_URL, STATE_URL])
                self.assertEqual([item["authorization"] for item in transport.requests],
                                 [None, BASIC])

    def test_redirect_before_authentication_sends_no_credentials(self):
        client, transport = client_with(
            lambda _: (302, {"Location": "https://elsewhere.example/collect"}, b""))
        with self.assertRaises(collection.CameraError) as caught:
            client.state()
        self.assertEqual(caught.exception.code, "redirect_blocked")
        self.assertEqual(transport.requests,
                         [{"url": STATE_URL, "method": "GET", "authorization": None}])

    def test_basic_credentials_are_not_available_outside_camera_app_scope(self):
        for destination in ("https://elsewhere.example/local/face_recognition/api.cgi?op=state",
                            ORIGIN + "/axis-cgi/", ORIGIN + "/local/another_app/api.cgi"):
            with self.subTest(destination=destination):
                client, transport = client_with(lambda _: challenge())
                # This bypasses the client's fixed routes only to check that the
                # password manager itself will not answer an out-of-scope challenge.
                with self.assertRaises(urllib.error.HTTPError) as caught:
                    client.opener.open(destination, timeout=1)
                self.assertEqual(caught.exception.code, 401)
                self.assertEqual(transport.requests,
                                 [{"url": destination, "method": "GET", "authorization": None}])


if __name__ == "__main__":
    unittest.main()
