#!/usr/bin/env python3
"""Create a private SFace gallery from explicitly supplied reference photos.

Only normalized embeddings and display names are written. Reference photographs
remain in their original location. Run this script on your computer, then copy
private/gallery.json to the ACAP's localdata directory and restart the app.
"""
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Itamar Shalev
from __future__ import annotations

import argparse
from datetime import date
import glob
import json
import math
import os
import re
import secrets
from pathlib import Path
import sys
import tempfile
import unicodedata
from typing import Any

from fetch_model import MODEL_SHA256, ensure_models

ROOT = Path(__file__).resolve().parents[1]
MAX_GALLERY_BYTES = 16 * 1024 * 1024
MAX_IMAGE_BYTES = 25 * 1024 * 1024
MAX_PEOPLE = 1000
MAX_TEMPLATES_PER_PERSON = 20
MAX_TOTAL_TEMPLATES = 2000
MAX_DIMENSION = 4096
MAX_REFERENCE_EDGE = 1600
MAX_DETECTION_EDGE = 640
IMAGE_EXTENSIONS = {".jpg", ".jpeg", ".png", ".bmp", ".webp", ".tif", ".tiff"}


def validate_name(value: Any, reserve_unknown: bool = True) -> str:
    """Return a safe display name without silently renaming an enrolled person."""
    if not isinstance(value, str) or not value or value != value.strip():
        raise ValueError("A name must be nonempty text without surrounding whitespace")
    if len(value.encode("utf-8")) > 96 or (reserve_unknown and value.casefold() == "unknown"):
        raise ValueError("Name is too long (96 UTF-8 bytes max) or reserved (Unknown)")
    if any(unicodedata.category(char)[0] == "C" or char in "\u2028\u2029" for char in value):
        raise ValueError("Names cannot contain control or formatting characters")
    if unicodedata.normalize("NFC", value) != value:
        raise ValueError("Name must use NFC Unicode normalization")
    return value


def valid_identifier(value: Any, prefix: str) -> bool:
    return (isinstance(value, str) and len(value) == 33 and value[0] == prefix
            and all(char in "0123456789abcdef" for char in value[1:]))


def validate_gallery(data: Any) -> dict[str, Any]:
    """Validate the native-reader schema without requiring NumPy or OpenCV."""
    if not isinstance(data, dict):
        raise ValueError("Gallery must be a JSON object")
    if type(data.get("schema_version")) is not int or data["schema_version"] != 1:
        raise ValueError("Unsupported gallery schema_version; expected 1")
    if data.get("model_sha256") != MODEL_SHA256["sface"]:
        raise ValueError("Gallery model fingerprint does not match the pinned SFace model")
    dimension = data.get("embedding_dimension")
    if type(dimension) is not int or not 1 <= dimension <= MAX_DIMENSION:
        raise ValueError("embedding_dimension must be an integer in [1, 4096]")
    people = data.get("people")
    if not isinstance(people, list) or len(people) > MAX_PEOPLE:
        raise ValueError("Gallery must contain a people list of at most 1000 people")
    groups = data.get("groups", [])
    if not isinstance(groups, list) or len(groups) > 50:
        raise ValueError("Gallery may contain at most 50 groups")
    group_ids: set[str] = set()
    group_names: set[str] = set()
    for group in groups:
        if not isinstance(group, dict) or not valid_identifier(group.get("id"), "g"):
            raise ValueError("Group identifiers are invalid")
        name = validate_name(group.get("name"), reserve_unknown=False)
        folded = name.translate(str.maketrans("ABCDEFGHIJKLMNOPQRSTUVWXYZ", "abcdefghijklmnopqrstuvwxyz"))
        if group["id"] in group_ids or folded in group_names:
            raise ValueError("Group names and identifiers must be unique")
        color = group.get("color", "#3985ff")
        if not isinstance(color, str) or not re.fullmatch(r"#[0-9A-Fa-f]{6}", color):
            raise ValueError("Group color must use #RRGGBB")
        group_ids.add(group["id"])
        group_names.add(folded)
    names: set[str] = set()
    person_ids: set[str] = set()
    reference_ids: set[str] = set()
    image_ids: set[str] = set()
    total_templates = 0
    for person in people:
        if not isinstance(person, dict):
            raise ValueError("Each person must be an object")
        name = validate_name(person.get("name"))
        if not isinstance(person.get("enabled", True), bool):
            raise ValueError("Enabled must be a boolean")
        notes = person.get("notes", "")
        if not isinstance(notes, str) or len(notes.encode("utf-8")) > 1024:
            raise ValueError("Notes must be text up to 1024 UTF-8 bytes")
        start, end = (person.get(field, "") for field in ("valid_from", "valid_until"))
        for value in (start, end):
            if not isinstance(value, str) or (value and date.fromisoformat(value).isoformat() != value):
                raise ValueError("Use UTC calendar dates in YYYY-MM-DD format")
        if start and end and start > end:
            raise ValueError("The end date cannot precede the start date")
        if name in names:
            raise ValueError("Gallery contains duplicate names")
        names.add(name)
        if "id" in person:
            if not valid_identifier(person["id"], "p") or person["id"] in person_ids:
                raise ValueError("Person identifiers must be valid and unique")
            person_ids.add(person["id"])
        templates = person.get("templates")
        if not isinstance(templates, list) or not 1 <= len(templates) <= MAX_TEMPLATES_PER_PERSON:
            raise ValueError("Each person needs between 1 and 20 templates")
        total_templates += len(templates)
        if total_templates > MAX_TOTAL_TEMPLATES:
            raise ValueError("Gallery cannot contain more than 2000 templates")
        for vector in templates:
            if not isinstance(vector, list) or len(vector) != dimension:
                raise ValueError("An embedding has the wrong dimension")
            if any(type(value) not in (int, float) or not math.isfinite(value)
                   or abs(value) > 1.0001 for value in vector):
                raise ValueError("An embedding contains a nonnumeric, nonfinite, or unnormalized value")
            norm = math.sqrt(math.fsum(value * value for value in vector))
            if abs(norm - 1.0) > 0.001:
                raise ValueError("All embeddings must have unit L2 norm")
        memberships = person.get("group_ids", [])
        if (not isinstance(memberships, list) or len(memberships) > 50
                or any(not valid_identifier(group, "g") or group not in group_ids for group in memberships)
                or len(memberships) != len(set(memberships))):
            raise ValueError("Person group memberships must name existing unique groups")
        images = person.get("reference_images", [])
        if (not isinstance(images, list) or len(images) > len(templates)
                or any(not valid_identifier(image, "r") or image in image_ids for image in images)
                or len(set(images)) != len(images)):
            raise ValueError("Reference image identifiers must be valid and unique")
        image_ids.update(images)
        refs = person.get("references")
        if "references" in person:
            if not isinstance(refs, list) or len(refs) != len(templates):
                raise ValueError("Reference metadata must match the template list")
            mapped_images = []
            photographed_refs = set()
            for ref in refs:
                if (not isinstance(ref, dict) or not valid_identifier(ref.get("id"), "r")
                        or ref["id"] in reference_ids or not isinstance(ref.get("image_id"), str)):
                    raise ValueError("Reference metadata is invalid")
                reference_ids.add(ref["id"])
                if ref["image_id"]:
                    if not valid_identifier(ref["image_id"], "r"):
                        raise ValueError("Reference image metadata is invalid")
                    mapped_images.append(ref["image_id"])
                    photographed_refs.add(ref["id"])
            if images != mapped_images:
                raise ValueError("Reference image metadata is inconsistent")
            primary = person.get("primary_reference_id", "")
            if not isinstance(primary, str) or (primary and primary not in photographed_refs):
                raise ValueError("Primary reference must have an image")
    return data


def update_person_templates(person: dict[str, Any], templates: list[list[float]], replace: bool) -> None:
    """Keep native profile metadata aligned when adding imageless CLI references."""
    combined = templates if replace else person["templates"] + templates
    if len(combined) > MAX_TEMPLATES_PER_PERSON:
        raise ValueError("This person would exceed 20 templates; use --replace to replace "
                         "their references with this selection")
    modern = any(field in person for field in ("references", "reference_images", "primary_reference_id", "id", "group_ids"))
    if modern:
        previous = person.get("references")
        if previous is None:
            images = person.get("reference_images", [])
            offset = len(person["templates"]) - len(images)
            previous = [{"id": "r" + secrets.token_hex(16), "image_id": ""} for _ in range(offset)]
            previous.extend({"id": image, "image_id": image} for image in images)
        added = [{"id": "r" + secrets.token_hex(16), "image_id": ""} for _ in templates]
        refs = added if replace else previous + added
        person["references"] = refs
        person["reference_images"] = [ref["image_id"] for ref in refs if ref["image_id"]]
        first_photo = next((ref["id"] for ref in refs if ref["image_id"]), "")
        person["primary_reference_id"] = "" if replace else person.get("primary_reference_id", first_photo)
    person["templates"] = combined


def load_gallery(path: Path) -> dict[str, Any] | None:
    if not path.exists():
        return None
    if not path.is_file() or not 0 < path.stat().st_size <= MAX_GALLERY_BYTES:
        raise ValueError("Gallery must be a nonempty regular file of at most 16 MiB")
    # Duplicate JSON keys are rejected instead of silently accepting the last one.
    def unique_keys(items: list[tuple[str, Any]]) -> dict[str, Any]:
        result: dict[str, Any] = {}
        for key, value in items:
            if key in result:
                raise ValueError("Gallery contains duplicate JSON keys")
            result[key] = value
        return result

    data = json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=unique_keys)
    return validate_gallery(data)


def save_gallery(path: Path, data: dict[str, Any]) -> None:
    """Atomically replace the gallery only after validating the entire update."""
    validate_gallery(data)
    payload = json.dumps(data, ensure_ascii=False, allow_nan=False, indent=2) + "\n"
    if len(payload.encode("utf-8")) > MAX_GALLERY_BYTES:
        raise ValueError("Serialized gallery exceeds the 16 MiB limit")
    path.parent.mkdir(parents=True, exist_ok=True)
    temp_name: str | None = None
    try:
        with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", newline="\n",
                                         dir=path.parent, prefix=".gallery-", suffix=".tmp",
                                         delete=False) as stream:
            temp_name = stream.name
            # POSIX installations keep biometric templates readable only by owner.
            if os.name == "posix":
                os.chmod(temp_name, 0o600)
            stream.write(payload)
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(temp_name, path)
        temp_name = None
    finally:
        if temp_name is not None:
            Path(temp_name).unlink(missing_ok=True)


def image_paths(values: list[str]) -> list[Path]:
    selected: list[Path] = []
    for value in values:
        path = Path(value).expanduser()
        if path.is_dir():
            candidates = sorted(p for p in path.iterdir()
                                if p.is_file() and p.suffix.lower() in IMAGE_EXTENSIONS)
        elif path.is_file():
            candidates = [path]
        else:
            candidates = [Path(p) for p in sorted(glob.glob(str(path))) if Path(p).is_file()]
        if not candidates:
            raise ValueError(f"No reference photographs found for: {value}")
        selected.extend(candidates)
    # Repeated paths should not give the same photograph extra voting weight.
    selected = list(dict.fromkeys(path.resolve() for path in selected))
    if not 1 <= len(selected) <= MAX_TEMPLATES_PER_PERSON:
        raise ValueError("Supply 1 to 20 reference photographs for one person")
    return selected


def bounded_image_size(width: int, height: int, max_edge: int) -> tuple[int, int]:
    """Fit an image inside max_edge without upscaling or changing its aspect ratio."""
    scale = min(1.0, max_edge / max(width, height))
    return max(1, round(width * scale)), max(1, round(height * scale))


def map_detection_to_reference(face: Any, detection_size: tuple[int, int],
                               reference_size: tuple[int, int]) -> Any:
    """Map a YuNet box and five landmarks back to the SFace source image.

    Integer resize rounding can produce slightly different horizontal and
    vertical ratios. The final confidence field is not a coordinate.
    """
    mapped = face.copy()
    scale_x = reference_size[0] / detection_size[0]
    scale_y = reference_size[1] / detection_size[1]
    for index in range(0, 14, 2):
        mapped[index] *= scale_x
        mapped[index + 1] *= scale_y
    return mapped


def enroll(args: argparse.Namespace) -> tuple[Path, int, int]:
    name = validate_name(unicodedata.normalize("NFC", args.name))
    paths = image_paths(args.images)
    gallery_path = args.gallery.expanduser().resolve()
    gallery = load_gallery(gallery_path)

    try:
        import cv2 as cv
        import numpy as np
    except ImportError as exc:
        raise RuntimeError("Install enrollment dependencies first: "
                           "python -m pip install -r requirements-enroll.txt") from exc

    if not hasattr(cv, "FaceDetectorYN") or not hasattr(cv, "FaceRecognizerSF"):
        raise RuntimeError("This OpenCV installation does not include YuNet and SFace")
    cv.setNumThreads(1)
    models = ensure_models(args.model_dir.expanduser().resolve())
    detector = cv.FaceDetectorYN.create(str(models["yunet"]), "", (320, 320),
                                       args.score, 0.3, 500,
                                       cv.dnn.DNN_BACKEND_OPENCV, cv.dnn.DNN_TARGET_CPU)
    recognizer = cv.FaceRecognizerSF.create(str(models["sface"]), "",
                                           cv.dnn.DNN_BACKEND_OPENCV, cv.dnn.DNN_TARGET_CPU)

    templates: list[list[float]] = []
    dimension: int | None = None
    for path in paths:
        if not 0 < path.stat().st_size <= MAX_IMAGE_BYTES:
            raise ValueError(f"Reference photo must be nonempty and at most 25 MiB: {path.name}")
        encoded = np.fromfile(str(path), dtype=np.uint8)
        image = cv.imdecode(encoded, cv.IMREAD_COLOR)
        if image is None or image.size == 0:
            raise ValueError(f"Cannot decode reference photograph: {path.name}")
        height, width = image.shape[:2]
        if height * width > 32_000_000:
            raise ValueError(f"Reference photo exceeds 32 megapixels: {path.name}")
        reference_size = bounded_image_size(width, height, MAX_REFERENCE_EDGE)
        if reference_size != (width, height):
            image = cv.resize(image, reference_size, interpolation=cv.INTER_AREA)
        height, width = image.shape[:2]
        reference_size = (width, height)
        # Large close-up faces can fall outside YuNet's useful detection scale.
        # Detect on a bounded image, then align SFace from the higher-detail source.
        detection_size = bounded_image_size(width, height, MAX_DETECTION_EDGE)
        detection_image = image if detection_size == reference_size else cv.resize(
            image, detection_size, interpolation=cv.INTER_AREA)
        detector.setInputSize(detection_size)
        _, faces = detector.detect(detection_image)
        count = 0 if faces is None else len(faces)
        if count != 1:
            raise ValueError(f"{path.name}: expected exactly one visible face, detected {count}. "
                             "Use a clear photograph containing only the person being enrolled.")
        face = faces[0]
        if not np.isfinite(face).all() or min(float(face[2]), float(face[3])) < 50:
            raise ValueError(f"{path.name}: face is invalid or too small "
                             "(minimum 50 pixels in the detection image)")
        if np.linalg.norm(face[4:6] - face[6:8]) < 1.0:
            raise ValueError(f"{path.name}: eye landmarks could not be aligned reliably")
        face = map_detection_to_reference(face, detection_size, reference_size)
        aligned = recognizer.alignCrop(image, face)
        embedding = recognizer.feature(aligned).reshape(-1).astype(np.float64)
        norm = float(np.linalg.norm(embedding))
        if not np.isfinite(embedding).all() or not math.isfinite(norm) or norm < 1e-8:
            raise ValueError(f"{path.name}: recognition model returned invalid features")
        if not 1 <= embedding.size <= MAX_DIMENSION:
            raise ValueError("Recognition model returned an unsupported embedding dimension")
        if dimension is not None and embedding.size != dimension:
            raise ValueError("Recognition model returned inconsistent embedding dimensions")
        dimension = int(embedding.size)
        templates.append((embedding / norm).tolist())
        print(f"Validated reference {len(templates)}/{len(paths)}")

    if gallery is None:
        gallery = {"schema_version": 1, "model_sha256": MODEL_SHA256["sface"],
                   "embedding_dimension": dimension, "people": []}
    if gallery["embedding_dimension"] != dimension:
        raise ValueError("Existing gallery uses a different embedding dimension")
    existing = next((person for person in gallery["people"] if person["name"] == name), None)
    if existing is not None:
        update_person_templates(existing, templates, args.replace)
    else:
        gallery["people"].append({"name": name, "templates": templates})
    save_gallery(gallery_path, gallery)
    return gallery_path, len(gallery["people"]), len(templates)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--name", required=True, help="Display name for this person (e.g. Itamar)")
    parser.add_argument("--images", nargs="+", required=True,
                        help="Reference image files, directories, or quoted wildcard patterns")
    parser.add_argument("--gallery", type=Path, default=ROOT / "private" / "gallery.json")
    parser.add_argument("--model-dir", type=Path, default=ROOT / "models")
    parser.add_argument("--score", type=float, default=0.9,
                        help="YuNet enrollment detection threshold, default 0.9")
    parser.add_argument("--replace", action="store_true",
                        help="Replace this person's existing references instead of appending")
    args = parser.parse_args(argv)
    if not math.isfinite(args.score) or not 0.1 <= args.score <= 1.0:
        parser.error("--score must be in [0.1, 1.0]")
    try:
        path, people_count, added = enroll(args)
    except (ValueError, OSError, RuntimeError) as exc:
        print(f"Enrollment failed: {exc}", file=sys.stderr)
        return 1
    except Exception as exc:
        # OpenCV exceptions may come from several native backend entry points.
        print(f"Enrollment failed ({type(exc).__name__}): {exc}", file=sys.stderr)
        return 1
    print(f"Saved {added} reference template(s); gallery now contains {people_count} person(s).")
    print(f"Private gallery: {path}")
    print("Copy this gallery to the camera's ACAP localdata directory and restart the app.")
    print("Keep gallery.json and reference photographs out of GitHub.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
