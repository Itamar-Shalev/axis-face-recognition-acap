#!/usr/bin/env python3
"""Build an unsigned development EAP without editing tracked configuration."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import uuid

if __package__:
    from .fetch_model import ensure_models
else:
    from fetch_model import ensure_models

PROJECT_ROOT = Path(__file__).resolve().parents[1]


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


def prepare_context(context: Path, vendor_id: str, models: dict[str, Path], vendor_name: str | None = None) -> None:
    """Only public application inputs enter the Docker context."""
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
            prepare_context(context, args.vendor_id, models, args.vendor)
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
