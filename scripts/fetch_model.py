#!/usr/bin/env python3
"""Download the two public OpenCV models and verify their exact bytes.

This script downloads pretrained models only. It does not download, upload, or
read personal photographs or enrollment galleries.
"""

from __future__ import annotations

import argparse
import hashlib
import os
from pathlib import Path
import tempfile
import urllib.error
import urllib.request

ZOO_COMMIT = "48b10fa505aeb51fbd127fc60a5c660040e823b7"
MODEL_BASE = (
    "https://media.githubusercontent.com/media/opencv/opencv_zoo/"
    + ZOO_COMMIT
    + "/models/"
)
MODELS = {
    "yunet": {
        "filename": "face_detection_yunet_2023mar.onnx",
        "directory": "face_detection_yunet",
        "sha256": "8f2383e4dd3cfbb4553ea8718107fc0423210dc964f9f4280604804ed2552fa4",
        "size": 232589,
        "license": "MIT",
    },
    "sface": {
        "filename": "face_recognition_sface_2021dec.onnx",
        "directory": "face_recognition_sface",
        "sha256": "0ba9fbfa01b5270c96627c4ef784da859931e02f04419c829e83484087c34e79",
        "size": 38696353,
        "license": "Apache-2.0",
    },
}
MODEL_SHA256 = {key: model["sha256"] for key, model in MODELS.items()}


def verify_model(path: Path, model_key: str) -> Path:
    """Reject truncated files, HTML downloads, LFS pointers, and changed models."""
    model = MODELS[model_key]
    if not path.is_file():
        raise ValueError(f"Model file not found: {path}")
    if path.stat().st_size != model["size"]:
        raise ValueError(
            f"Incorrect size for {path.name}: expected {model['size']} bytes, "
            f"got {path.stat().st_size}. This may be a Git LFS pointer."
        )
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    if digest.hexdigest() != model["sha256"]:
        raise ValueError(f"SHA-256 verification failed for {path.name}")
    return path


def ensure_model(model_dir: Path, model_key: str) -> Path:
    """Use a verified cached model, or download and atomically install it."""
    model_dir = Path(model_dir).resolve()
    model_dir.mkdir(parents=True, exist_ok=True)
    model = MODELS[model_key]
    destination = model_dir / str(model["filename"])
    if destination.exists():
        return verify_model(destination, model_key)
    url = MODEL_BASE + str(model["directory"]) + "/" + str(model["filename"])
    request = urllib.request.Request(
        url, headers={"User-Agent": "axis-face-recognition-acap/0.1"}
    )
    file_descriptor, temporary_name = tempfile.mkstemp(
        prefix=".model-download-", suffix=".partial", dir=model_dir
    )
    temporary_path = Path(temporary_name)
    try:
        with os.fdopen(file_descriptor, "wb") as output:
            with urllib.request.urlopen(request, timeout=60) as response:
                total = 0
                while True:
                    chunk = response.read(1024 * 1024)
                    if not chunk:
                        break
                    total += len(chunk)
                    if total > int(model["size"]):
                        raise ValueError(
                            f"Download exceeds expected size for {model['filename']}"
                        )
                    output.write(chunk)
        verify_model(temporary_path, model_key)
        temporary_path.replace(destination)
    finally:
        temporary_path.unlink(missing_ok=True)
    print(f"Verified {destination.name}")
    return destination


def ensure_models(model_dir: Path) -> dict[str, Path]:
    """Return verified local paths for YuNet and SFace."""
    return {key: ensure_model(Path(model_dir), key) for key in MODELS}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--output-dir",
        type=Path,
        default=Path(__file__).resolve().parents[1] / "models",
        help="cache directory; default: the project's models directory",
    )
    parser.add_argument(
        "--verify-only",
        action="store_true",
        help="check existing files without accessing the network",
    )
    args = parser.parse_args()
    try:
        if args.verify_only:
            for key, model in MODELS.items():
                verify_model(args.output_dir / str(model["filename"]), key)
            print("Both model files passed size and SHA-256 verification.")
        else:
            ensure_models(args.output_dir)
    except (OSError, ValueError, urllib.error.URLError) as error:
        parser.exit(1, f"Model preparation failed: {error}\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
