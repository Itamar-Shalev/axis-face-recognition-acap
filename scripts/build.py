#!/usr/bin/env python3
"""Build an unsigned development EAP without editing tracked configuration."""

from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import tarfile
import tempfile
import io
import uuid

if __package__:
    from .fetch_model import ensure_models
else:
    from fetch_model import ensure_models

PROJECT_ROOT = Path(__file__).resolve().parents[1]
_CONTRACT_SPEC = importlib.util.spec_from_file_location(
    "face_lab_dlpu_contract", PROJECT_ROOT / "tools" / "artpec9" / "runtime_contract.py"
)
_CONTRACT_MODULE = importlib.util.module_from_spec(_CONTRACT_SPEC)
_CONTRACT_SPEC.loader.exec_module(_CONTRACT_MODULE)
MAX_DLPU_MODEL_BYTES = 4 * 1024 * 1024
MAX_DLPU_METADATA_BYTES = 256 * 1024
MAX_DLPU_CONTRACT_BYTES = 64 * 1024


def valid_vendor_id(value: str) -> str:
    value = value.strip()
    if not re.fullmatch(r"[0-9A-Fa-f]{10}", value):
        raise argparse.ArgumentTypeError(
            "Use the exact vendorId from the Developer Mode app "
            "(exactly 10 hexadecimal characters; preserve letter case)."
        )
    if value in {"__VENDOR_ID__", "12345abcde", "YOUR_VENDOR_ID", "your-vendor-id"}:
        raise argparse.ArgumentTypeError("Replace the example vendorId with your own value.")
    return value


def _candidate_file(path: Path, maximum: int) -> bytes:
    metadata = path.lstat()
    if not stat.S_ISREG(metadata.st_mode) or not 0 < metadata.st_size <= maximum:
        raise ValueError(f"DLPU candidate file must be a bounded regular file: {path.name}")
    with path.open("rb") as stream:
        value = stream.read(maximum + 1)
    if len(value) != metadata.st_size or len(value) > maximum:
        raise ValueError(f"DLPU candidate changed while reading: {path.name}")
    return value


def _candidate_json(data: bytes) -> dict:
    def unique(pairs):
        result = {}
        for key, value in pairs:
            if key in result:
                raise ValueError("Duplicate DLPU metadata key")
            result[key] = value
        return result
    def finite_only(_value):
        raise ValueError("Non-finite DLPU metadata")
    value = json.loads(data.decode("utf-8"), object_pairs_hook=unique, parse_constant=finite_only)
    if not isinstance(value, dict):
        raise ValueError("DLPU metadata must be a JSON object")
    return value


def validate_dlpu_candidate(directory: Path) -> tuple[bytes, dict]:
    """Validate only the three explicitly named local candidate files.

    Real calibration and successful host checks permit a *device-validation*
    candidate, not an assertion that the camera compiler or accuracy passed.
    The returned immutable bytes avoid re-reading a changed model after hashing.
    """
    model = _candidate_file(directory / "yunet_candidate_int8.tflite", MAX_DLPU_MODEL_BYTES)
    if len(model) < 16 or model[4:8] != b"TFL3":
        raise ValueError("DLPU candidate is not a TFLite model (missing TFL3 header)")
    root_offset = int.from_bytes(model[:4], "little")
    if root_offset < 8 or root_offset % 4 or root_offset > len(model) - 4:
        raise ValueError("DLPU candidate has an invalid TFLite root offset")
    report = _candidate_json(_candidate_file(directory / "yunet_candidate_report.json", MAX_DLPU_METADATA_BYTES))
    supplied_contract = _candidate_json(_candidate_file(directory / "yunet_runtime.json", MAX_DLPU_CONTRACT_BYTES))
    try:
        expected_contract = _CONTRACT_MODULE.build_yunet_runtime_contract(report)
    except (KeyError, TypeError, ValueError) as error:
        raise ValueError(f"Invalid DLPU conversion report: {error}") from error
    if expected_contract["calibration"]["kind"] != "representative_images":
        raise ValueError("Synthetic calibration models are diagnostic-only and cannot be packaged")
    if supplied_contract != expected_contract:
        raise ValueError("DLPU runtime contract does not exactly match the conversion report")
    if type(report.get("size_bytes")) is not int or report["size_bytes"] != len(model):
        raise ValueError("DLPU model size does not match the conversion report")
    if hashlib.sha256(model).hexdigest() != expected_contract["model_sha256"]:
        raise ValueError("DLPU model SHA-256 does not match the conversion report")
    return model, expected_contract


# Allow reuse of the exact, previously shipped detector without exporting the
# private conversion report or any representative images. This is a content
# pin for each archive, not a general-purpose signature verifier.
BASE_EAP_SHA256 = "40cc4216ccfbc809c4e3457482181d8d46529023c4d82419ad1f522dbe534b41"
BASE_MODEL_SHA256 = "32785a1ee488de7adf418a9cfa864b0e1c5a005a579b6f39900c9e8750aabfa5"
BASE_CONTRACT_SHA256 = "e712679580b16a2458f562902134b31778a0f388b31637566150b3b679240e1e"


SIGNED_040_SHA256 = "a606b702bf4bef8a562fcce1ec1e130d71000bceb799257324e3258f361738b4"
SIGNED_040_CONTRACT_SHA256 = "85f7b259cbe855cab24560f00f2fef5475421a44a2517c28384cc7080159ba8a"


def prior_detector(path: Path) -> tuple[bytes, dict]:
    data = _candidate_file(path, 96 * 1024 * 1024)
    archive_hash = hashlib.sha256(data).hexdigest()
    contract_hash = {BASE_EAP_SHA256: BASE_CONTRACT_SHA256,
                     SIGNED_040_SHA256: SIGNED_040_CONTRACT_SHA256}.get(archive_hash)
    if contract_hash is None:
        raise ValueError("Expected the exact signed 0.3.0 or 0.4.0 EAP (SHA-256 mismatch)")
    with tarfile.open(fileobj=io.BytesIO(data), mode="r:gz") as archive:
        def read_one(name, maximum, digest):
            entry = archive.getmember(name)
            if not entry.isfile() or not 0 < entry.size <= maximum:
                raise ValueError(f"Invalid member {name}")
            with archive.extractfile(entry) as source:
                content = source.read(maximum + 1)
            if len(content) != entry.size or hashlib.sha256(content).hexdigest() != digest:
                raise ValueError(f"Incorrect digest for {name}")
            return content
        model = read_one("model/yunet_int8.tflite", MAX_DLPU_MODEL_BYTES, BASE_MODEL_SHA256)
        contract = _candidate_json(read_one("model/yunet_runtime.json", MAX_DLPU_CONTRACT_BYTES,
                                             contract_hash))
    if contract.get("model_sha256") != BASE_MODEL_SHA256 or contract.get("backend") != "a9-dlpu-tflite":
        raise ValueError("Incorrect contract for the shipped YuNet model")
    return model, contract


def prepare_context(context: Path, vendor_id: str, models: dict[str, Path], vendor_name: str | None = None,
                    dlpu_candidate_dir: Path | None = None, prior_eap: Path | None = None) -> None:
    """Only public application inputs enter the Docker context."""
    candidate = validate_dlpu_candidate(dlpu_candidate_dir) if dlpu_candidate_dir is not None else None
    if prior_eap is not None:
        if candidate is not None:
            raise ValueError("Choose only one detector source")
        candidate = prior_detector(prior_eap)
    app_destination = context / "app"
    app_destination.mkdir(parents=True)
    allowed_names = {"Makefile", "manifest.json", "LICENSE"}
    allowed_suffixes = {".c", ".cc", ".cpp", ".h", ".hpp"}
    for source in (PROJECT_ROOT / "app").iterdir():
        if source.is_file() and (
            source.name in allowed_names or source.suffix in allowed_suffixes
        ):
            shutil.copy2(source, app_destination / source.name)
    # Explicit public asset lists, never recursive application-data copies.
    for relative in (
        "html/index.html", "html/app.js", "html/app.css",
        "html/live.js", "html/live.css", "html/dashboard.js", "html/dashboard.css",
        "html/gallery.js", "html/gallery.css", "html/rules.js", "html/rules.css",
        "third_party/json.hpp", "third_party/nlohmann-JSON-LICENSE.txt",
    ):
        source = PROJECT_ROOT / "app" / relative
        if source.is_file():
            target = app_destination / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(source, target)
    licenses = PROJECT_ROOT / "app" / "licenses"
    if licenses.is_dir():
        shutil.copytree(licenses, app_destination / "licenses")
    manifest_path = app_destination / "manifest.json"
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    manifest["acapPackageConf"]["setup"]["vendorId"] = valid_vendor_id(vendor_id)
    if vendor_name:
        if len(vendor_name.encode("utf-8")) > 128 or any(ord(c) < 32 for c in vendor_name):
            raise ValueError("Vendor name must be the exact portal name, at most 128 UTF-8 bytes without controls.")
        manifest["acapPackageConf"]["setup"]["vendor"] = vendor_name
    manifest_path.write_text(
        json.dumps(manifest, indent=2, ensure_ascii=True) + "\n", encoding="utf-8"
    )
    model_destination = app_destination / "model"
    model_destination.mkdir()
    for model in models.values():
        shutil.copy2(model, model_destination / model.name)
    if candidate:
        model_data, contract = candidate
        (model_destination / "yunet_int8.tflite").write_bytes(model_data)
        (model_destination / "yunet_runtime.json").write_text(json.dumps(contract, indent=2) + "\n", encoding="utf-8")
    shutil.copy2(PROJECT_ROOT / "Dockerfile", context / "Dockerfile")


def run(command: list[str], **kwargs: object) -> None:
    subprocess.run(command, check=True, **kwargs)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--vendor-id",
        type=valid_vendor_id,
        default=os.environ.get("ACAP_VENDOR_ID"),
        help="vendorId shown by the camera's Developer Mode app; "
             "can also be set in ACAP_VENDOR_ID",
    )
    parser.add_argument("--model-dir", type=Path, default=PROJECT_ROOT / "models")
    detector = parser.add_mutually_exclusive_group()
    detector.add_argument("--reuse-detector-from", type=Path, metavar="SIGNED_EAP",
                          help="reuse the SHA-256 pinned YuNet model from the signed 0.3.0 or 0.4.0 installer")
    detector.add_argument("--dlpu-candidate-dir", type=Path,
                        help="optional local YuNet candidate directory: int8 TFLite, conversion report and runtime contract; "
                             "requires at least 100 real calibration images and successful host checks")
    parser.add_argument("--vendor", default=os.environ.get("ACAP_VENDOR_NAME") or None,
                        help="exact vendor name shown by the ACAP signing service; default uses the project vendor")
    parser.add_argument("--output-dir", type=Path, default=PROJECT_ROOT / "dist")
    parser.add_argument(
        "--jobs", type=int, default=2,
        help="parallel OpenCV compilation jobs; default 2 to limit memory usage",
    )
    args = parser.parse_args()
    if args.vendor_id is None:
        parser.error("--vendor-id is required, or set ACAP_VENDOR_ID")
    if not 1 <= args.jobs <= 32:
        parser.error("--jobs must be between 1 and 32")
    if shutil.which("docker") is None:
        parser.error("Docker was not found. Install and start Docker Desktop, then retry.")

    build_id = uuid.uuid4().hex[:12]
    image_name = f"axis-face-recognition-build:{build_id}"
    container_name = f"axis-face-recognition-export-{build_id}"
    container_created = False
    image_created = False
    try:
        run(["docker", "info"], stdout=subprocess.DEVNULL)
        models = ensure_models(args.model_dir)
        with tempfile.TemporaryDirectory(prefix="axis-face-build-") as temporary:
            temporary_path = Path(temporary)
            context = temporary_path / "context"
            context.mkdir()
            prepare_context(context, args.vendor_id, models, args.vendor, args.dlpu_candidate_dir, args.reuse_detector_from)
            if args.dlpu_candidate_dir or args.reuse_detector_from:
                print("Including a calibrated YuNet DLPU candidate. Camera compilation, accuracy and performance still require validation.")
            else:
                print("No DLPU candidate included: this package does not enable accelerated inference by itself; the CPU detector remains available.")
            run([
                "docker", "build", "--platform=linux/amd64",
                "--build-arg", f"BUILD_JOBS={args.jobs}",
                "--tag", image_name, str(context),
            ])
            image_created = True
            run([
                "docker", "create", "--platform=linux/amd64",
                "--name", container_name, image_name,
            ])
            container_created = True
            extracted = temporary_path / "output"
            run(["docker", "cp", f"{container_name}:/opt/output", str(extracted)])
            packages = sorted(extracted.glob("*.eap"))
            if len(packages) != 1:
                raise RuntimeError(
                    f"Expected one EAP package; received {len(packages)}."
                )
            # The artifact only contains application binaries and public models.
            # Enrollment photos and galleries never enter this build context.
            args.output_dir.mkdir(parents=True, exist_ok=True)
            checksums = []
            for package in packages:
                target = args.output_dir / package.name
                shutil.copy2(package, target)
                digest = hashlib.sha256(target.read_bytes()).hexdigest()
                checksums.append(f"{digest}  {target.name}\n")
            for notice in extracted.glob("*LICENSE.txt"):
                shutil.copy2(notice, args.output_dir / notice.name)
            (args.output_dir / "SHA256SUMS").write_text(
                "".join(checksums), encoding="utf-8"
            )
            print(f"Built unsigned development package: {args.output_dir / packages[0].name}")
            print("Install on a matching Developer Mode camera, then perform the hardware smoke test.")
    except (OSError, ValueError, RuntimeError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"Build failed: {error}\n")
    finally:
        if container_created:
            subprocess.run(
                ["docker", "rm", container_name], check=False,
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            )
        if image_created:
            subprocess.run(
                ["docker", "image", "rm", image_name], check=False,
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
