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
    def candidate_fixture(self, directory, *, synthetic=False):
        directory.mkdir(parents=True)
        # A packaging-only bounded TFL3 fixture. It is deliberately not an
        # executable model; real graph compilation belongs to SDK/device tests.
        payload = (12).to_bytes(4, "little") + b"TFL3" + bytes(24)
        report = json.loads((ROOT / "tools/artpec9/host_smoke_report.json").read_text())["models"]["yunet"]
        if not synthetic:
            report["status"] = "candidate_needs_device_and_accuracy_validation"
            report["calibration_count"] = 100
        report["size_bytes"] = len(payload)
        report["candidate_sha256"] = hashlib.sha256(payload).hexdigest()
        contract = build._CONTRACT_MODULE.build_yunet_runtime_contract(report)
        (directory / "yunet_candidate_int8.tflite").write_bytes(payload)
        (directory / "yunet_candidate_report.json").write_text(json.dumps(report))
        (directory / "yunet_runtime.json").write_text(json.dumps(contract))
        return payload, report, contract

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

    def test_dlpu_candidate_requires_real_calibration_and_verified_model_bytes(self):
        with tempfile.TemporaryDirectory() as temporary:
            candidate = Path(temporary) / "candidate"
            payload, _report, contract = self.candidate_fixture(candidate)
            actual_model, actual_contract = build.validate_dlpu_candidate(candidate)
            self.assertEqual(actual_model, payload)
            self.assertEqual(actual_contract, contract)
            (candidate / "yunet_candidate_int8.tflite").write_bytes(payload[:-1] + b"x")
            with self.assertRaisesRegex(ValueError, "SHA-256"):
                build.validate_dlpu_candidate(candidate)
            (candidate / "yunet_candidate_int8.tflite").write_bytes(payload[:-1])
            with self.assertRaisesRegex(ValueError, "size"):
                build.validate_dlpu_candidate(candidate)
            (candidate / "yunet_candidate_int8.tflite").write_bytes(b"not a TFLite file")
            with self.assertRaisesRegex(ValueError, "TFL3"):
                build.validate_dlpu_candidate(candidate)

    def test_dlpu_synthetic_and_mismatched_contracts_are_never_packaged(self):
        with tempfile.TemporaryDirectory() as temporary:
            synthetic = Path(temporary) / "smoke"
            self.candidate_fixture(synthetic, synthetic=True)
            with self.assertRaisesRegex(ValueError, "diagnostic-only"):
                build.validate_dlpu_candidate(synthetic)
            candidate = Path(temporary) / "candidate"
            _payload, _report, contract = self.candidate_fixture(candidate)
            contract["preprocessing"]["color_order"] = "RGB"
            (candidate / "yunet_runtime.json").write_text(json.dumps(contract))
            with self.assertRaisesRegex(ValueError, "exactly match"):
                build.validate_dlpu_candidate(candidate)

    def test_dlpu_candidate_rejects_symlink_and_nonfinite_metadata(self):
        with tempfile.TemporaryDirectory() as temporary:
            candidate = Path(temporary) / "candidate"
            payload, report, _contract = self.candidate_fixture(candidate)
            report["float_translation_max_relative_error"] = float("nan")
            (candidate / "yunet_candidate_report.json").write_text(json.dumps(report))
            with self.assertRaisesRegex(ValueError, "Non-finite"):
                build.validate_dlpu_candidate(candidate)
            model = candidate / "yunet_candidate_int8.tflite"
            model.unlink()
            alternate = Path(temporary) / "alternate"
            alternate.write_bytes(payload)
            model.symlink_to(alternate)
            with self.assertRaisesRegex(ValueError, "regular file"):
                build.validate_dlpu_candidate(candidate)

    def test_dlpu_context_copies_only_model_and_contract_not_private_calibration(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary) / "project"
            app = root / "app"
            app.mkdir(parents=True)
            (app / "manifest.json").write_text(json.dumps({"acapPackageConf": {"setup": {"vendorId": "__VENDOR_ID__"}}}))
            (root / "Dockerfile").write_text("FROM scratch\n")
            candidate = Path(temporary) / "candidate"
            payload, _report, contract = self.candidate_fixture(candidate)
            (candidate / "gallery.json").write_text("PRIVATE BIOMETRIC DATA")
            (candidate / "face.jpg").write_bytes(b"PRIVATE PHOTO")
            (candidate / "calibration").mkdir()
            (candidate / "calibration" / "capture.jpg").write_bytes(b"PRIVATE CALIBRATION")
            context = Path(temporary) / "context"
            context.mkdir()
            with mock.patch.object(build, "PROJECT_ROOT", root):
                build.prepare_context(context, "aBcD123456", {}, "Test Vendor", candidate)
            copied = {str(path.relative_to(context)) for path in context.rglob("*") if path.is_file()}
            self.assertEqual(copied, {"app/manifest.json", "app/model/yunet_int8.tflite", "app/model/yunet_runtime.json", "Dockerfile"})
            self.assertEqual((context / "app/model/yunet_int8.tflite").read_bytes(), payload)
            self.assertEqual(json.loads((context / "app/model/yunet_runtime.json").read_text()), contract)

    def test_dlpu_packaging_enforces_runtime_file_size_limits(self):
        with tempfile.TemporaryDirectory() as temporary:
            candidate = Path(temporary) / "candidate"
            payload, _report, _contract = self.candidate_fixture(candidate)
            model_path = candidate / "yunet_candidate_int8.tflite"
            model_path.write_bytes(payload + bytes(4 * 1024 * 1024 + 1 - len(payload)))
            with self.assertRaisesRegex(ValueError, "bounded regular file"):
                build.validate_dlpu_candidate(candidate)
            model_path.write_bytes(payload)
            contract_path = candidate / "yunet_runtime.json"
            body = contract_path.read_bytes()
            contract_path.write_bytes(body + b" " * (64 * 1024 + 1 - len(body)))
            with self.assertRaisesRegex(ValueError, "bounded regular file"):
                build.validate_dlpu_candidate(candidate)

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
        self.assertEqual(manifest["resources"]["deepLearningProcessor"], {"enabled": True, "required": False})
        self.assertIn("localdata/gallery.json", setup["runOptions"])


if __name__ == "__main__":
    unittest.main()
