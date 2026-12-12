#!/usr/bin/env python3
"""Measure the camera's reported analysis performance without changing settings.

Polls only Face Recognition Lab's read-only state endpoint. No images, names,
person identifiers, camera addresses or credentials are saved. Timings sample
the latest distinct analyzed frames, not every device job or preview-video FPS.
Select CPU in the app for a baseline, then collect a separate DLPU measurement.
"""

from __future__ import annotations

import argparse
from collections import Counter, defaultdict
from datetime import datetime, timezone
import getpass
import json
import math
from pathlib import Path
import re
import time
from typing import Callable

from collect_calibration import CameraClient, CameraError, PROJECT_ROOT, camera_origin, frame_sequence, save_private

BACKENDS = {"opencv-cpu", "a9-dlpu-tflite", "armnn-cpu-tflite", "none"}
STATES = {"cpu", "loading", "warming", "ready", "fallback", "failed"}
ERROR_CODES = {"authentication", "certificate", "connection", "read_timeout", "camera_unavailable",
               "response_size", "response_encoding", "response_truncated", "content_type",
               "invalid_state", "redirect_blocked", "http_status"}
TIMINGS = ("detector_ms", "recognition_ms", "preview_ms", "total_ms", "dlpu_job_ms", "reported_analysis_fps")


def finite(value, maximum: float = 60000) -> float | None:
    return float(value) if type(value) in (int, float) and 0 <= value <= maximum and math.isfinite(value) else None


def summary(values: list[float]) -> dict:
    if not values:
        return {"samples": 0, "min": None, "max": None, "mean": None, "p50": None, "p95": None}
    ordered = sorted(values)
    def percentile(fraction):
        position = (len(ordered) - 1) * fraction
        low, high = math.floor(position), math.ceil(position)
        return ordered[low] + (ordered[high] - ordered[low]) * (position - low)
    return {"samples": len(ordered), "min": round(ordered[0], 3), "max": round(ordered[-1], 3),
            "mean": round(sum(ordered) / len(ordered), 3), "p50": round(percentile(0.5), 3),
            "p95": round(percentile(0.95), 3)}


def safe_reason(message) -> str | None:
    """Do not copy free-form errors; they can contain paths or device addresses."""
    if not isinstance(message, str) or not message.strip():
        return None
    value = message[:4000].lower()
    if "timeout" in value or "timed out" in value:
        return "accelerator_timeout"
    if any(word in value for word in ("permission", "denied", "resource")):
        return "accelerator_access_unavailable"
    if any(word in value for word in ("contract", "calibrat", "sha", "checksum", "missing", "not found", "model")):
        return "model_missing_or_rejected"
    if any(word in value for word in ("backend", "device", "larod")):
        return "accelerator_backend_failure"
    return "accelerator_error_reported"


def backend_status(snapshot: dict) -> tuple[dict, str, str]:
    status = snapshot.get("status", {})
    status = status if isinstance(status, dict) else {}
    acceleration = status.get("acceleration")
    acceleration = acceleration if isinstance(acceleration, dict) else {}
    backend = acceleration.get("detector_backend")
    if not isinstance(backend, str) or backend not in BACKENDS:
        camera = snapshot.get("camera", {})
        backend = "opencv-cpu" if not acceleration and isinstance(camera, dict) and camera.get("backend") == "CPU" else "unreported"
    phase = acceleration.get("state")
    if not isinstance(phase, str) or phase not in STATES:
        phase = "cpu" if not acceleration and backend == "opencv-cpu" else "unreported"
    return acceleration, backend, phase


def measure(client: CameraClient, *, duration: float = 120, interval: float = 1,
            require_dlpu: bool = False, sleep: Callable[[float], None] = time.sleep,
            clock: Callable[[], float] = time.monotonic, progress: Callable[[str], None] = print) -> dict:
    if not math.isfinite(duration) or not 60 <= duration <= 300:
        raise ValueError("Measurement duration must be between 60 and 300 seconds.")
    if not math.isfinite(interval) or not 0.5 <= interval <= 5:
        raise ValueError("Polling interval must be between 0.5 and 5 seconds.")
    began, polls, successful, errors, consecutive_errors = clock(), 0, 0, 0, 0
    backend_counts, phase_counts, mode_counts, recognition_counts = Counter(), Counter(), Counter(), Counter()
    error_counts, reason_counts = Counter(), Counter()
    unique_counts, capture_counts, load_times = Counter(), [], []
    timing_values = defaultdict(lambda: {name: [] for name in TIMINGS})
    model_hashes, versions = set(), set()
    previous_seq, previous_uptime, last_sample_at = None, None, None
    restarts, preparation, unavailable, fallback, post_ready_unavailable, transitions, stalled = 0, 0, 0, 0, 0, 0, 0
    observed_dlpu = False
    final_dlpu_ready = False
    fatal, interrupted = False, False
    try:
        while clock() - began < duration:
            polls += 1
            try:
                snapshot = client.state()
                successful += 1
                status = snapshot.get("status", {})
                acceleration, backend, phase = backend_status(snapshot)
                backend_counts[backend] += 1
                phase_counts[phase] += 1
                mode = acceleration.get("requested_backend")
                mode_counts[mode if mode in ("cpu", "auto", "dlpu") else "unreported"] += 1
                recognition = acceleration.get("recognition_backend")
                recognition_counts[recognition if isinstance(recognition, str) and recognition in BACKENDS else "unreported"] += 1
                model_hash = acceleration.get("model_sha256")
                if isinstance(model_hash, str) and re.fullmatch(r"[0-9a-fA-F]{64}", model_hash):
                    model_hashes.add(model_hash.lower())
                version = snapshot.get("version")
                if isinstance(version, str) and re.fullmatch(r"[0-9]{1,3}\.[0-9]{1,3}\.[0-9]{1,3}", version):
                    versions.add(version)
                reason = safe_reason(acceleration.get("error"))
                if reason:
                    reason_counts[reason] += 1
                load = finite(acceleration.get("load_ms"), 3600000)
                if load is not None and (not load_times or load_times[-1] != load):
                    load_times.append(load)
                captures = status.get("captures_count")
                if type(captures) is int and 0 <= captures <= 10000000:
                    capture_counts.append(captures)
                if phase == "fallback":
                    fallback += 1
                preparing = phase in ("loading", "warming")
                preparation += int(preparing)
                sequence = frame_sequence(snapshot)
                performance = status.get("performance", {})
                performance = performance if isinstance(performance, dict) else {}
                frame_backend = performance.get("detector_backend")
                frame_matches = frame_backend is None or frame_backend == backend
                if "frame_seq" in performance and (type(performance["frame_seq"]) is not int or performance["frame_seq"] != sequence):
                    frame_matches = False
                # Old CPU versions have no per-frame backend tag. The first DLPU
                # version does; require that evidence for a hardware validation.
                if require_dlpu and backend == "a9-dlpu-tflite" and frame_backend is None:
                    frame_matches = False
                if sequence is not None and not frame_matches:
                    transitions += 1
                ready = backend == "a9-dlpu-tflite" and phase == "ready" and sequence is not None and frame_matches
                final_dlpu_ready = ready
                observed_dlpu |= ready
                if sequence is None:
                    unavailable += 1
                    if observed_dlpu and not preparing:
                        post_ready_unavailable += 1
                uptime = finite(status.get("uptime_s"), 10 * 365 * 24 * 3600)
                restarted = (uptime is not None and previous_uptime is not None and uptime < previous_uptime)
                if sequence is not None and previous_seq is not None and sequence < previous_seq:
                    restarted = True
                if restarted:
                    restarts += 1
                    previous_seq = None
                previous_uptime = uptime
                # Loading/compiling may keep CPU analysis going. Exclude that
                # preparation phase from steady-backend measurements explicitly.
                if sequence is not None and sequence != previous_seq and not preparing and frame_matches:
                    previous_seq = sequence
                    last_sample_at = clock()
                    unique_counts[backend] += 1
                    for name in TIMINGS:
                        value = (status.get("fps") if name == "reported_analysis_fps"
                                 else acceleration.get("inference_ms") if name == "dlpu_job_ms" and ready
                                 else None if name == "dlpu_job_ms" else performance.get(name))
                        numeric = finite(value, 240 if name == "reported_analysis_fps" else 60000)
                        if numeric is not None:
                            timing_values[backend][name].append(numeric)
                if last_sample_at is not None and not preparing and clock() - last_sample_at >= max(5, interval * 3):
                    stalled += 1
                    final_dlpu_ready = False
                consecutive_errors = 0
                if polls == 1 or polls % 10 == 0:
                    progress(f"Observed {polls} camera states; {sum(unique_counts.values())} distinct analyzed-frame samples; processor {backend}; state {phase}.")
            except CameraError as error:
                errors += 1
                consecutive_errors += 1
                code = error.code if error.code in ERROR_CODES else "camera_request_failed"
                error_counts[code] += 1
                final_dlpu_ready = False
                progress("A camera state request failed; it is counted in the report.")
                if not error.retryable or consecutive_errors >= 5:
                    fatal = True
                    break
            remaining = duration - (clock() - began)
            if remaining > 0:
                sleep(min(interval, remaining))
    except KeyboardInterrupt:
        interrupted = True
    elapsed = max(0, clock() - began)
    completed = not fatal and not interrupted and elapsed >= duration
    active_backends = set(unique_counts)
    reasons = []
    if not completed:
        reasons.append("measurement_interrupted" if interrupted else "measurement_incomplete")
    if sum(unique_counts.values()) < 2:
        reasons.append("insufficient_fresh_analyzed_frame_samples")
    if errors:
        reasons.append("camera_request_failures")
    if fallback:
        reasons.append("cpu_fallback_observed")
    if len(active_backends) > 1:
        reasons.append("multiple_active_backends_observed")
    if len(model_hashes) > 1:
        reasons.append("multiple_model_hashes_observed")
    if "none" in active_backends or "unreported" in active_backends:
        reasons.append("unverified_active_backend")
    if restarts:
        reasons.append("application_restarted")
    if stalled:
        reasons.append("analysis_counter_stalled")
    if phase_counts["failed"]:
        reasons.append("accelerator_failure_observed")
    if require_dlpu:
        if not observed_dlpu or unique_counts["a9-dlpu-tflite"] == 0:
            reasons.append("no_fresh_dlpu_frame_samples")
        if active_backends - {"a9-dlpu-tflite"}:
            reasons.append("non_dlpu_analysis_observed")
        if not final_dlpu_ready:
            reasons.append("dlpu_not_ready_at_end")
        if post_ready_unavailable:
            reasons.append("analysis_became_unavailable")
    passed = not reasons
    return {
        "schema_version": 1,
        "measurement_scope": "Read-only camera state polling; latest distinct analyzed-frame timings, not every inference job or preview-video FPS.",
        "percentile_method": "Linear interpolation of sorted sampled values (index = (n - 1) * percentile).",
        "preparation_policy": "Loading and warmup observations are counted but excluded from per-frame timing summaries.",
        "requested_duration_seconds": duration, "elapsed_seconds": round(elapsed, 3),
        "poll_interval_seconds": interval, "measurement_completed": completed,
        "require_dlpu": require_dlpu, "validation_passed": passed,
        "outcome": "passed" if passed else "interrupted" if interrupted else "failed",
        "validation_reasons": reasons, "camera_state_requests": polls,
        "successful_state_responses": successful,
        "request_failures": errors, "request_error_counts": dict(sorted(error_counts.items())),
        "backend_observation_counts": dict(sorted(backend_counts.items())),
        "state_observation_counts": dict(sorted(phase_counts.items())),
        "requested_mode_counts": dict(sorted(mode_counts.items())),
        "recognition_backend_counts": dict(sorted(recognition_counts.items())),
        "fallback_reason_counts": dict(sorted(reason_counts.items())),
        "preparation_observations": preparation, "analysis_unavailable_observations": unavailable,
        "backend_transition_observations": transitions,
        "stalled_analysis_observations": stalled,
        "cpu_fallback_observations": fallback, "application_restarts": restarts,
        "dlpu_ready_observed": observed_dlpu, "dlpu_ready_at_end": final_dlpu_ready,
        "unique_analyzed_frame_samples": sum(unique_counts.values()),
        "unique_samples_by_backend": dict(sorted(unique_counts.items())),
        "sampled_timings_by_backend": {backend: {name: summary(values) for name, values in timings.items()}
                                      for backend, timings in sorted(timing_values.items())},
        "model_sha256_values": sorted(model_hashes), "application_versions": sorted(versions),
        "distinct_model_preparation_times_ms": [round(value, 3) for value in load_times],
        "capture_counts": {"first": capture_counts[0] if capture_counts else None,
                           "last": capture_counts[-1] if capture_counts else None,
                           "min": min(capture_counts) if capture_counts else None,
                           "max": max(capture_counts) if capture_counts else None},
        "images_downloaded": False, "settings_changed": False,
    }


def prepare_report_path(path: Path) -> Path:
    output = path.expanduser().resolve()
    if output.suffix.lower() != ".json":
        raise ValueError("The measurement output must be a JSON file.")
    for parent in [output.parent, *output.parent.parents]:
        if parent == PROJECT_ROOT or (parent / ".git").exists():
            relative = output.relative_to(parent)
            if not relative.parts or relative.parts[0] != "private":
                raise ValueError("Within a Git project, measurement output must be under its private/ folder.")
            break
    if output.exists():
        raise ValueError("The measurement report already exists; choose a new output filename.")
    output.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
    return output


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--camera", required=True, type=camera_origin)
    parser.add_argument("--username", default="root", help="camera administrator account")
    parser.add_argument("--duration", type=float, default=120, help="60–300 seconds (default: 120)")
    parser.add_argument("--output", type=Path, help="private JSON report; defaults to private/benchmark-<UTC timestamp>.json")
    parser.add_argument("--require-dlpu", action="store_true", help="fail validation unless fresh frames use the ARTPEC-9 DLPU")
    parser.add_argument("--timeout", type=float, default=10, help="per-request timeout (1–30 seconds)")
    trust = parser.add_mutually_exclusive_group()
    trust.add_argument("--ca-file", type=Path, help="PEM certificate authority for the camera")
    trust.add_argument("--insecure", action="store_true", help="explicitly skip certificate verification for a trusted lab camera")
    args = parser.parse_args()
    if not math.isfinite(args.duration) or not 60 <= args.duration <= 300:
        parser.error("--duration must be between 60 and 300")
    if not math.isfinite(args.timeout) or not 1 <= args.timeout <= 30:
        parser.error("--timeout must be between 1 and 30")
    try:
        default_name = "benchmark-" + datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ") + ".json"
        output = prepare_report_path(args.output or Path("private") / default_name)
        print("This measurement only reads camera state. Choose the processor in the app before starting.")
        print("Use a comparable scene for separate CPU and DLPU runs, including the same number of visible faces.")
        print("The report contains aggregate performance data only; no face images or personal records are saved.")
        if args.insecure:
            print("TLS certificate verification is disabled for this explicitly selected lab camera.")
        password = getpass.getpass("Camera administrator password (not saved): ")
        client = CameraClient(args.camera, args.username, password, insecure=args.insecure,
                              ca_file=args.ca_file, timeout=args.timeout)
        del password
        report = measure(client, duration=args.duration, require_dlpu=args.require_dlpu)
        save_private(output, (json.dumps(report, indent=2, allow_nan=False) + "\n").encode("utf-8"))
        print(f"Measurement {report['outcome']}: {report['unique_analyzed_frame_samples']} distinct analyzed-frame samples, {report['request_failures']} failed requests.")
        if report["validation_reasons"]:
            print("Validation findings: " + ", ".join(report["validation_reasons"]))
        print("Aggregate report saved in the selected private output file.")
        return 0 if report["validation_passed"] else 130 if report["outcome"] == "interrupted" else 2
    except KeyboardInterrupt:
        print("\nMeasurement cancelled before collection began.")
        return 130
    except (CameraError, OSError, ValueError) as error:
        print(f"Measurement failed: {error}")
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
