"""Exercise read-only camera measurements without a camera or private images."""

import json
from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import measure_acceleration as measurement
from collect_calibration import CameraError


class Clock:
    def __init__(self):
        self.value = 0

    def now(self):
        return self.value

    def sleep(self, seconds):
        self.value += seconds


def snapshot(index=0, *, backend="a9-dlpu-tflite", phase="ready", mode="auto", sequence=None):
    seq = index + 1 if sequence is None else sequence
    return {"version": "0.3.0", "camera": {"backend": "CPU", "address": "192.0.2.23"},
            "people": [{"name": "Private Person", "id": "private-person-id"}],
            "captures": [{"id": "private-capture-id", "image": "private-image"}],
            "settings": {"webhook_token": "private-token"},
            "status": {"running": True, "frame_seq": seq, "frame_age_seconds": 0.2,
                       "fps": 8.5, "uptime_s": index + 100, "captures_count": 25 + index,
                       "performance": {"frame_seq": seq, "detector_backend": backend,
                                       "detector_ms": 10 + index, "recognition_ms": 20,
                                       "total_ms": 35 + index, "preview_ms": 5},
                       "acceleration": {"requested_backend": mode, "state": phase,
                                        "detector_backend": backend, "recognition_backend": "opencv-cpu",
                                        "model_sha256": "a" * 64, "model_name": "private-model-path",
                                        "load_ms": 12000, "inference_ms": 5 + index, "error": ""}}}


class Camera:
    def __init__(self, generate=snapshot):
        self.calls = 0
        self.generate = generate

    def state(self):
        index = self.calls
        self.calls += 1
        return self.generate(index)

    def frame(self, *_):
        raise AssertionError("Measurement must never download an image")


def run(camera=None, **kwargs):
    clock = Clock()
    return measurement.measure(camera or Camera(), duration=60, clock=clock.now, sleep=clock.sleep,
                               progress=lambda _: None, **kwargs)


class MeasurementTests(unittest.TestCase):
    def test_hardware_measurement_uses_distinct_camera_frames_and_calculates_percentiles(self):
        camera = Camera()
        report = run(camera, require_dlpu=True)
        self.assertTrue(report["validation_passed"])
        self.assertEqual(report["camera_state_requests"], 60)
        self.assertEqual(camera.calls, 60)
        self.assertEqual(report["unique_analyzed_frame_samples"], 60)
        self.assertEqual(report["unique_samples_by_backend"], {"a9-dlpu-tflite": 60})
        metrics = report["sampled_timings_by_backend"]["a9-dlpu-tflite"]
        self.assertEqual(metrics["detector_ms"], {"samples": 60, "min": 10, "max": 69, "mean": 39.5, "p50": 39.5, "p95": 66.05})
        self.assertEqual(metrics["dlpu_job_ms"]["p95"], 61.05)
        self.assertEqual(metrics["reported_analysis_fps"]["mean"], 8.5)
        self.assertEqual(report["capture_counts"], {"first": 25, "last": 84, "min": 25, "max": 84})
        self.assertFalse(report["images_downloaded"])
        self.assertFalse(report["settings_changed"])

    def test_cpu_baseline_is_valid_but_cannot_pass_require_dlpu(self):
        def cpu(index):
            return snapshot(index, backend="opencv-cpu", phase="cpu", mode="cpu")
        baseline = run(Camera(cpu))
        self.assertTrue(baseline["validation_passed"])
        self.assertFalse(baseline["dlpu_ready_observed"])
        self.assertEqual(baseline["sampled_timings_by_backend"]["opencv-cpu"]["dlpu_job_ms"]["samples"], 0)
        hardware = run(Camera(cpu), require_dlpu=True)
        self.assertFalse(hardware["validation_passed"])
        self.assertIn("non_dlpu_analysis_observed", hardware["validation_reasons"])

    def test_initial_compilation_is_reported_but_not_mixed_into_ready_timings(self):
        def loading(index):
            return snapshot(index, backend="opencv-cpu", phase="loading") if index < 10 else snapshot(index)
        report = run(Camera(loading), require_dlpu=True)
        self.assertTrue(report["validation_passed"])
        self.assertEqual(report["preparation_observations"], 10)
        self.assertEqual(report["backend_observation_counts"]["opencv-cpu"], 10)
        self.assertNotIn("opencv-cpu", report["sampled_timings_by_backend"])
        self.assertEqual(report["unique_analyzed_frame_samples"], 50)
        self.assertEqual(report["sampled_timings_by_backend"]["a9-dlpu-tflite"]["detector_ms"]["min"], 20)

    def test_frame_backend_or_sequence_mismatch_is_skipped_during_switch(self):
        def switching(index):
            value = snapshot(index)
            if index == 0:
                value["status"]["performance"]["detector_backend"] = "opencv-cpu"
                value["status"]["performance"]["detector_ms"] = 9999
            if index == 1:
                value["status"]["performance"]["frame_seq"] = 1
            return value
        report = run(Camera(switching), require_dlpu=True)
        self.assertTrue(report["validation_passed"])
        self.assertEqual(report["backend_transition_observations"], 2)
        self.assertEqual(report["unique_analyzed_frame_samples"], 58)
        self.assertEqual(report["sampled_timings_by_backend"]["a9-dlpu-tflite"]["detector_ms"]["max"], 69)

    def test_require_dlpu_rejects_missing_per_frame_backend_evidence(self):
        def untagged(index):
            value = snapshot(index)
            del value["status"]["performance"]["detector_backend"]
            return value
        report = run(Camera(untagged), require_dlpu=True)
        self.assertFalse(report["validation_passed"])
        self.assertEqual(report["unique_analyzed_frame_samples"], 0)
        self.assertIn("no_fresh_dlpu_frame_samples", report["validation_reasons"])

    def test_repeated_polled_frame_is_not_counted_as_multiple_latency_samples(self):
        report = run(Camera(lambda index: snapshot(index, sequence=index // 2 + 1)), require_dlpu=True)
        self.assertEqual(report["unique_analyzed_frame_samples"], 30)
        self.assertEqual(report["sampled_timings_by_backend"]["a9-dlpu-tflite"]["detector_ms"]["samples"], 30)
        self.assertEqual(report["application_restarts"], 0)

    def test_frozen_frame_counter_fails_even_if_server_keeps_claiming_running(self):
        report = run(Camera(lambda index: snapshot(index, sequence=1)), require_dlpu=True)
        self.assertFalse(report["validation_passed"])
        self.assertEqual(report["unique_analyzed_frame_samples"], 1)
        self.assertGreater(report["stalled_analysis_observations"], 0)
        self.assertIn("analysis_counter_stalled", report["validation_reasons"])
        self.assertFalse(report["dlpu_ready_at_end"])

    def test_fallback_never_silently_passes_and_error_details_are_redacted(self):
        def fallback(index):
            value = snapshot(index, backend="opencv-cpu", phase="fallback")
            value["status"]["acceleration"]["error"] = "Model at /private/Private Person failed on192.0.2.23;token=private-token"
            return value
        for require in (False, True):
            report = run(Camera(fallback), require_dlpu=require)
            self.assertFalse(report["validation_passed"])
            self.assertEqual(report["cpu_fallback_observations"], 60)
            self.assertIn("cpu_fallback_observed", report["validation_reasons"])
            self.assertEqual(report["fallback_reason_counts"], {"model_missing_or_rejected": 60})
            text = json.dumps(report)
            for private_value in ("Private Person", "private-person-id", "private-capture-id", "private-image", "private-token", "192.0.2.23", "private-model-path"):
                self.assertNotIn(private_value, text)

    def test_disconnections_are_counted_and_fail_validation_even_if_camera_recovers(self):
        def flaky(index):
            if index in (5, 6):
                raise CameraError("connection", "private-token", retryable=True)
            return snapshot(index)
        report = run(Camera(flaky), require_dlpu=True)
        self.assertFalse(report["validation_passed"])
        self.assertEqual(report["request_failures"], 2)
        self.assertEqual(report["successful_state_responses"], 58)
        self.assertEqual(report["request_error_counts"], {"connection": 2})
        self.assertTrue(report["dlpu_ready_at_end"])
        self.assertNotIn("private-token", json.dumps(report))

    def test_authentication_failure_stops_without_images_or_mutations(self):
        def denied(_):
            raise CameraError("authentication", "private-password")
        camera = Camera(denied)
        report = run(camera, require_dlpu=True)
        self.assertEqual(camera.calls, 1)
        self.assertFalse(report["measurement_completed"])
        self.assertEqual(report["request_error_counts"], {"authentication": 1})
        self.assertNotIn("private-password", json.dumps(report))

    def test_model_changes_mixed_processors_and_restart_make_comparisons_invalid(self):
        def mixed(index):
            value = snapshot(index, backend="opencv-cpu" if index < 20 else "a9-dlpu-tflite", phase="cpu" if index < 20 else "ready")
            if index >= 30:
                value["status"]["acceleration"]["model_sha256"] = "b" * 64
                value["status"]["uptime_s"] = index - 30
            return value
        report = run(Camera(mixed))
        self.assertFalse(report["validation_passed"])
        self.assertIn("multiple_active_backends_observed", report["validation_reasons"])
        self.assertIn("multiple_model_hashes_observed", report["validation_reasons"])
        self.assertIn("application_restarted", report["validation_reasons"])
        self.assertEqual(report["application_restarts"], 1)

    def test_invalid_numbers_and_malformed_metadata_cannot_pollute_or_leak_into_report(self):
        def malformed(index):
            value = snapshot(index)
            acceleration = value["status"]["acceleration"]
            acceleration["model_sha256"] = "private-token"
            acceleration["recognition_backend"] = {"private": "name"}
            value["status"]["performance"]["detector_ms"] = float("nan")
            value["status"]["performance"]["recognition_ms"] = -1
            value["status"]["performance"]["total_ms"] = 10 ** 1000
            value["status"]["fps"] = float("inf")
            return value
        report = run(Camera(malformed), require_dlpu=True)
        self.assertEqual(report["model_sha256_values"], [])
        self.assertEqual(report["recognition_backend_counts"], {"unreported": 60})
        metrics = report["sampled_timings_by_backend"]["a9-dlpu-tflite"]
        for key in ("detector_ms", "recognition_ms", "total_ms", "reported_analysis_fps"):
            self.assertEqual(metrics[key]["samples"], 0)
        text = json.dumps(report, allow_nan=False)
        self.assertNotIn("private-token", text)

    def test_interrupt_produces_partial_report_and_does_not_count_failed_read_as_success(self):
        def interrupted(index):
            if index == 5:
                raise KeyboardInterrupt
            return snapshot(index)
        report = run(Camera(interrupted), require_dlpu=True)
        self.assertEqual(report["outcome"], "interrupted")
        self.assertEqual(report["successful_state_responses"], 5)
        self.assertEqual(report["unique_analyzed_frame_samples"], 5)
        self.assertFalse(report["validation_passed"])

    def test_output_is_private_json_and_never_overwrites_an_existing_report(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary) / "repository"
            (root / ".git").mkdir(parents=True)
            with self.assertRaises(ValueError):
                measurement.prepare_report_path(root / "benchmark.json")
            output = measurement.prepare_report_path(root / "private" / "benchmark-dlpu.json")
            output.write_text("previous report")
            with self.assertRaises(ValueError):
                measurement.prepare_report_path(output)
            self.assertEqual(output.read_text(), "previous report")
            with self.assertRaises(ValueError):
                measurement.prepare_report_path(root / "private" / "benchmark.txt")


if __name__ == "__main__":
    unittest.main()
