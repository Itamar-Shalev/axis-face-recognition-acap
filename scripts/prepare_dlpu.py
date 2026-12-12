#!/usr/bin/env python3
"""Prepare a private YuNet DLPU candidate using local Docker Desktop.

The host needs only Python and a local Linux-container Docker engine. Dependencies
are installed in a public-input-only image; conversion runs without networking.
The resolved Docker CLI directory is added only to child-process PATH values.
"""

from __future__ import annotations

import argparse
from datetime import datetime
import hashlib
import json
import os
from pathlib import Path
import secrets
import shutil
import subprocess
import sys
import tempfile
from urllib.parse import urlsplit

if __package__:
    from .build import validate_dlpu_candidate
    from .fetch_model import ensure_model
else:
    from build import validate_dlpu_candidate
    from fetch_model import ensure_model


PROJECT_ROOT = Path(__file__).resolve().parents[1]
MODEL_FILENAME = "face_detection_yunet_2023mar.onnx"
IMAGE_SUFFIXES = {".jpg", ".jpeg", ".png", ".bmp"}
CONTEXT_FILES = ("prepare_models.py", "runtime_contract.py", "requirements.txt")
DOCKERFILE = """FROM python:3.12-slim-bookworm
ENV PYTHONDONTWRITEBYTECODE=1 PYTHONUNBUFFERED=1 PIP_DISABLE_PIP_VERSION_CHECK=1
RUN apt-get update && apt-get install -y --no-install-recommends libgomp1 libstdc++6 \\
    && rm -rf /var/lib/apt/lists/*
WORKDIR /opt/face-lab-tools
COPY requirements.txt ./requirements.txt
RUN python -m pip install --no-cache-dir -r requirements.txt
COPY prepare_models.py runtime_contract.py ./
ENTRYPOINT ["python", "/opt/face-lab-tools/prepare_models.py"]
"""


def _is_link(path: Path) -> bool:
    return path.is_symlink() or bool(getattr(path, "is_junction", lambda: False)())


def _plain_path(path: Path) -> Path:
    """Reject links before resolving a host path used by Docker."""
    path = Path(path).expanduser().absolute()
    for component in (path, *path.parents):
        if _is_link(component):
            raise ValueError(f"Use a real folder/file, not a symbolic link or junction: {component}")
    path = path.resolve()
    if any(character in str(path) for character in (",", '"', "\r", "\n", "\0")):
        raise ValueError("Docker bind paths cannot contain commas, quotes or line breaks. Move the project to a simple folder path.")
    return path


def _directory(path: Path) -> Path:
    path = _plain_path(path)
    if not path.is_dir():
        raise ValueError(f"Folder not found: {path}")
    return path


def select_calibration(project_root: Path, requested: Path | None = None) -> Path:
    """Use an explicit folder, or the newest completed private collection."""
    project_root = _directory(project_root)
    if requested is not None:
        requested = Path(requested)
        return _directory(requested if requested.is_absolute() else project_root / requested)
    private = project_root / "private"
    if not private.is_dir():
        raise ValueError("No private calibration folder found. Run collection first, or pass --calibration-dir PATH.")
    private = _directory(private)
    candidates: list[tuple[int, str, Path]] = []
    for report_path in private.rglob("collection_report.json"):
        if _is_link(report_path):
            continue
        try:
            folder = _directory(report_path.parent)
            metadata = report_path.stat()
            if metadata.st_size > 256 * 1024:
                continue
            report = json.loads(report_path.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            continue
        if (isinstance(report, dict) and report.get("completed") is True
                and type(report.get("saved_count")) is int and report["saved_count"] >= 100):
            candidates.append((metadata.st_mtime_ns, str(folder), folder))
    if not candidates:
        raise ValueError("No completed collection with at least 100 images was found under private/. Pass --calibration-dir PATH to select another local dataset.")
    return max(candidates)[2]


def validate_images(directory: Path) -> int:
    """Check file count and exact duplicates, not scene quality or diversity."""
    directory = _directory(directory)
    images = []
    for path in directory.rglob("*"):
        if _is_link(path):
            raise ValueError(f"Calibration folders must not contain symbolic links or junctions: {path}")
        if path.suffix.lower() in IMAGE_SUFFIXES and path.is_file():
            images.append(path)
    if not 100 <= len(images) <= 10000:
        raise ValueError(f"Expected 100-10000 calibration images; found {len(images)} in {directory}.")
    hashes = set()
    for path in images:
        digest = hashlib.sha256()
        with path.open("rb") as stream:
            for chunk in iter(lambda: stream.read(1024 * 1024), b""):
                digest.update(chunk)
        hashes.add(digest.digest())
    if len(hashes) < 100:
        raise ValueError(f"At least 100 distinct images are required; only {len(hashes)} unique files were found.")
    return len(images)


def validate_output(output: Path, calibration: Path) -> Path:
    """Never overwrite an old candidate or write into calibration inputs."""
    output = _plain_path(output)
    calibration = _directory(calibration)
    if output == calibration or output.is_relative_to(calibration):
        raise ValueError("Output must be outside the calibration folder. Choose a separate private/dlpu-candidate folder.")
    if output.exists():
        raise ValueError(f"Output already exists and will not be overwritten: {output}. Choose a new --output-dir or omit it for an automatic name.")
    return output


def local_docker_endpoint(value: str) -> bool:
    """Allow only local Unix sockets or local Windows named pipes."""
    value = value.strip().replace("\\", "/")
    if value.startswith("unix:///"):
        endpoint = urlsplit(value)
        return not endpoint.netloc and len(endpoint.path) > 1 and not endpoint.query and not endpoint.fragment
    return (value.startswith("npipe:////./pipe/") and len(value) > len("npipe:////./pipe/"))


def docker_environment(executable: str) -> dict[str, str]:
    """Let Docker find its helper executables without changing the parent PATH."""
    environment = os.environ.copy()
    cli_directory = str(Path(executable).expanduser().absolute().parent)
    previous_path = environment.get("PATH", "")
    environment["PATH"] = cli_directory + (os.pathsep + previous_path if previous_path else "")
    return environment


def _docker_text(command: list[str], failure: str) -> str:
    result = subprocess.run(command, check=False, capture_output=True, text=True,
                            env=docker_environment(command[0]))
    if result.returncode != 0:
        raise RuntimeError(failure)
    return result.stdout.strip()


def find_docker_executable() -> str:
    """Find the CLI without changing PATH or searching unrelated folders."""
    executable = shutil.which("docker")
    if executable is not None:
        return executable
    if sys.platform == "win32":
        locations = (
            ("ProgramW6432", "Docker/Docker/resources/bin/docker.exe"),
            ("ProgramFiles", "Docker/Docker/resources/bin/docker.exe"),
            ("LOCALAPPDATA", "Programs/DockerDesktop/resources/bin/docker.exe"),
        )
        for variable, relative in locations:
            root = os.environ.get(variable, "").strip()
            if root:
                candidate = Path(root) / relative
                if candidate.is_file():
                    return str(candidate)
    raise RuntimeError(
        "The Docker command-line tool is not accessible to this terminal. Docker Desktop may already be installed. "
        "Close and reopen PowerShell after installation, then retry. For a custom Docker Desktop installation, "
        "make its resources/bin folder available on this terminal's PATH. If Desktop is not installed, install it first."
    )


def check_docker() -> str:
    executable = find_docker_executable()
    override = os.environ.get("DOCKER_HOST", "").strip()
    if override and not local_docker_endpoint(override):
        raise RuntimeError("Remote Docker engines are not supported for private calibration. Select the local Docker Desktop context and remove the remote DOCKER_HOST setting.")
    context = _docker_text([executable, "context", "show"],
                           "Could not read the Docker context. Start Docker Desktop and retry.")
    endpoint = _docker_text([executable, "context", "inspect", context, "--format", "{{.Endpoints.docker.Host}}"],
                            "Could not inspect the Docker context. Select the local Docker Desktop context and retry.")
    if not local_docker_endpoint(endpoint):
        raise RuntimeError("The selected Docker context is remote. Select a local Docker Desktop Unix socket or named-pipe context; private images must stay on this computer.")
    operating_system = _docker_text([executable, "info", "--format", "{{.OSType}}"],
                                    "Docker is not running. Open Docker Desktop, wait for its engine to start, then retry.")
    if operating_system != "linux":
        raise RuntimeError("Docker is using Windows containers. Switch Docker Desktop to Linux containers, then retry.")
    return executable


def create_context(context: Path, project_root: Path) -> str:
    """Create an allowlisted build context containing only public tool files."""
    context = Path(context)
    context.mkdir(parents=True, exist_ok=True)
    if any(context.iterdir()):
        raise ValueError("Converter build context must be empty.")
    digest = hashlib.sha256()
    for name in (*CONTEXT_FILES, "Dockerfile"):
        if name == "Dockerfile":
            data = DOCKERFILE.encode("utf-8")
        else:
            source = _plain_path(Path(project_root) / "tools" / "artpec9" / name)
            if not source.is_file():
                raise ValueError(f"Missing conversion tool: tools/artpec9/{name}. Download the complete feat/artpec9-dlpu-detector branch.")
            data = source.read_bytes()
        (context / name).write_bytes(data)
        digest.update(name.encode("ascii") + b"\0" + data + b"\0")
    return "axis-face-dlpu-converter:" + digest.hexdigest()[:24]


def conversion_command(image_tag: str, model: Path, calibration: Path, output: Path) -> list[str]:
    model = _plain_path(model)
    calibration = _directory(calibration)
    output = _plain_path(output)
    return [
        "docker", "run", "--rm", "--platform", "linux/amd64", "--network", "none",
        "--mount", f"type=bind,source={model},target=/model/yunet.onnx,readonly",
        "--mount", f"type=bind,source={calibration},target=/calibration,readonly",
        "--mount", f"type=bind,source={output},target=/output",
        "--workdir", "/output", image_tag,
        "--kind", "yunet", "--model", "/model/yunet.onnx",
        "--calibration-dir", "/calibration", "--output", "/output",
    ]


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--calibration-dir", type=Path,
                        help="local image folder; default: newest completed collection under project private/")
    parser.add_argument("--output-dir", type=Path,
                        help="new candidate folder; default: a unique folder under private/dlpu-candidate/")
    args = parser.parse_args(argv)
    try:
        calibration = select_calibration(PROJECT_ROOT, args.calibration_dir)
        count = validate_images(calibration)
        print(f"Selected calibration folder: {calibration}", flush=True)
        print(f"Found {count} images with at least 100 distinct files. Scene variety still needs review.", flush=True)
        docker = check_docker()
        print(f"Using Docker CLI: {docker}", flush=True)
        requested_output = args.output_dir
        if requested_output is None:
            name = "yunet-" + datetime.now().strftime("%Y%m%d-%H%M%S") + "-" + secrets.token_hex(3)
            requested_output = PROJECT_ROOT / "private" / "dlpu-candidate" / name
        elif not requested_output.is_absolute():
            requested_output = PROJECT_ROOT / requested_output
        output = validate_output(requested_output, calibration)
        models = _plain_path(PROJECT_ROOT / "models")
        _plain_path(models / MODEL_FILENAME)
        model = _plain_path(ensure_model(models, "yunet"))
        with tempfile.TemporaryDirectory(prefix="face-lab-converter-") as temporary:
            context = Path(temporary) / "context"
            tag = create_context(context, PROJECT_ROOT)
            print("Preparing the cached Linux Python 3.12 converter image. The first build downloads dependencies.", flush=True)
            subprocess.run([docker, "build", "--platform=linux/amd64", "--tag", tag, str(context)],
                           check=True, env=docker_environment(docker))
        output = validate_output(output, calibration)
        output.mkdir(parents=True, exist_ok=False)
        print("Converting locally with networking disabled; calibration images are read-only.", flush=True)
        command = conversion_command(tag, model, calibration, output)
        command[0] = docker
        subprocess.run(command, check=True, env=docker_environment(docker))
        validate_dlpu_candidate(output)
        print(f"DLPU candidate preparation complete: {output}", flush=True)
        print("Created yunet_candidate_int8.tflite, yunet_candidate_report.json and yunet_runtime.json.", flush=True)
        print("Host conversion checks passed. Camera DLPU loading, accuracy and performance are not yet verified.", flush=True)
        return 0
    except KeyboardInterrupt:
        print("Preparation interrupted. Existing photos were not changed; any partial output remains in its new folder.", file=sys.stderr)
        return 130
    except subprocess.CalledProcessError as error:
        print(f"Preparation failed: Docker exited with code {error.returncode}. Check the error lines above. No candidate has been accepted.", file=sys.stderr)
    except (OSError, ValueError, RuntimeError) as error:
        print(f"Preparation failed: {error}", file=sys.stderr)
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
