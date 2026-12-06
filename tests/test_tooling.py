"""Exercise packaging isolation, verification failures, and deployment inputs."""
import argparse
import hashlib
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import build
import deploy_gallery
import fetch_model
from test_enrollment import sample_gallery


class ToolingTests(unittest.TestCase):
    def test_vendor_id_is_explicit_and_preserves_case(self):
        self.assertEqual(build.valid_vendor_id("aBcD123456"), "aBcD123456")
        for value in ("", "__VENDOR_ID__", "12345abcde", "z123456789", "aabbcc", "abcde12345;id"):
            with self.subTest(value=value):
                with self.assertRaises(argparse.ArgumentTypeError):
                    build.valid_vendor_id(value)

    def test_build_context_excludes_private_and_runtime_data(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary) / "project"
            app = root / "app"
            app.mkdir(parents=True)
            (app / "face_detection.cpp").write_text("// test source\n")
            (app / "Makefile").write_text("all:\n\ttrue\n")
            (app / "LICENSE").write_text("test license\n")
            manifest = {"acapPackageConf": {"setup": {"vendorId": "__VENDOR_ID__"}}}
            manifest_path = app / "manifest.json"
            manifest_path.write_text(json.dumps(manifest))
            (root / "Dockerfile").write_text("FROM scratch\n")
            for private_dir in (root / "private", app / "localdata"):
                private_dir.mkdir()
                (private_dir / "gallery.json").write_text("PRIVATE DATA")
            (app / "private-photo.jpg").write_bytes(b"PRIVATE IMAGE")
            model = Path(temporary) / "public-model.onnx"
            model.write_bytes(b"public test model")
            context = Path(temporary) / "context"
            context.mkdir()
            before = manifest_path.read_bytes()
            with mock.patch.object(build, "PROJECT_ROOT", root):
                build.prepare_context(context, "aBcD123456", {"test": model})
            self.assertEqual(manifest_path.read_bytes(), before)
            self.assertFalse((context / "private").exists())
            self.assertFalse((context / "app" / "localdata").exists())
            self.assertFalse((context / "app" / "private-photo.jpg").exists())
            self.assertEqual(json.loads((context / "app" / "manifest.json").read_text())
                             ["acapPackageConf"]["setup"]["vendorId"], "aBcD123456")

    def test_model_verification_rejects_truncation_and_corruption(self):
        payload = b"synthetic public model fixture"
        model = {"filename": "fixture.onnx", "size": len(payload),
                 "sha256": hashlib.sha256(payload).hexdigest()}
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "fixture.onnx"
            with mock.patch.dict(fetch_model.MODELS, {"test": model}):
                path.write_bytes(payload)
                self.assertEqual(fetch_model.verify_model(path, "test"), path)
                path.write_bytes(payload[:-1])
                with self.assertRaises(ValueError):
                    fetch_model.verify_model(path, "test")
                path.write_bytes(b"x" * len(payload))
                with self.assertRaises(ValueError):
                    fetch_model.verify_model(path, "test")

    def test_deployment_rejects_shell_and_ssh_option_inputs(self):
        for value in ("-oProxyCommand=bad", "camera;id", "user@camera", "https://camera", "camera\nother"):
            with self.subTest(value=value):
                with self.assertRaises(argparse.ArgumentTypeError):
                    deploy_gallery.host_value(value)
        with self.assertRaises(argparse.ArgumentTypeError):
            deploy_gallery.user_value("user;id")
        command = deploy_gallery.command("camera.example", "acap-face_recognition", 22)
        self.assertEqual(command[0], "ssh")
        self.assertEqual(command[-2], "acap-face_recognition@camera.example")
        self.assertNotIn("StrictHostKeyChecking=no", " ".join(command))

    def test_deployment_validates_gallery_before_transfer(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "gallery.json"
            path.write_text(json.dumps(sample_gallery()))
            self.assertTrue(deploy_gallery.read_gallery(path))
            path.write_text('{"people":[{"name":"test"}]}')
            with self.assertRaises(ValueError):
                deploy_gallery.read_gallery(path)

    def test_target_manifest_matches_application(self):
        manifest = json.loads((ROOT / "app" / "manifest.json").read_text())
        setup = manifest["acapPackageConf"]["setup"]
        self.assertEqual(setup["appName"], "face_recognition")
        self.assertEqual(setup["vendorId"], "__VENDOR_ID__")
        self.assertEqual(setup["compatibleOsVersions"][0]["min"], "13.0.114")
        self.assertNotIn("deepLearningProcessor", manifest["resources"])
        self.assertIn("localdata/gallery.json", setup["runOptions"])


if __name__ == "__main__":
    unittest.main()
