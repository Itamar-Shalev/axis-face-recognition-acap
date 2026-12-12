#!/usr/bin/env python3
"""Prepare a private YuNet DLPU candidate using Docker or explicit native Python.

By default, the host needs Python and a local Linux-container Docker engine. Dependencies
are installed in a public-input-only image; conversion runs without networking.
The resolved Docker CLI directory is added only to child-process PATH values.
Container startup and status checks use bounded calls without streaming attach/wait.
--native uses a separate local CPython 3.12 environment and leaves system packages alone.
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
import time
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
DOCKER_TIMEOUT_SECONDS = 45
CONVERSION_TIMEOUT_SECONDS = 120 * 60
POLL_INTERVAL_SECONDS = 2
PROGRESS_INTERVAL_SECONDS = 15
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
PYTHON_PROBE = (
    "import json,platform,struct,sys,sysconfig; "
    "print(json.dumps({'executable':sys.executable,'version':list(sys.version_info[:2]),"
    "'implementation':platform.python_implementation(),'bits':struct.calcsize('P')*8,"
    "'platform':sysconfig.get_platform(),'prefix':sys.prefix,'base_prefix':sys.base_prefix}))"
)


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


def _docker_text(command: list[str], failure: str, *, include_stderr: bool = False) -> str:
    try:
        result = subprocess.run(command, check=False, capture_output=True, text=True,
                                encoding="utf-8", errors="replace", timeout=DOCKER_TIMEOUT_SECONDS,
                                env=docker_environment(command[0]))
    except subprocess.TimeoutExpired as error:
        raise RuntimeError(f"{failure} Docker did not respond within {DOCKER_TIMEOUT_SECONDS} seconds.") from error
    if result.returncode != 0:
        details = (result.stderr or result.stdout or "").strip()[-2000:]
        raise RuntimeError(f"{failure}\n{details}" if details else failure)
    return (result.stdout + ("\n" + result.stderr if include_stderr else "")).strip()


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
        "docker", "create", "--pull=never", "--platform", "linux/amd64", "--network", "none",
        "--mount", f"type=bind,source={model},target=/model/yunet.onnx,readonly",
        "--mount", f"type=bind,source={calibration},target=/calibration,readonly",
        "--mount", f"type=bind,source={output},target=/output",
        "--workdir", "/output", image_tag,
        "--kind", "yunet", "--model", "/model/yunet.onnx",
        "--calibration-dir", "/calibration", "--output", "/output",
    ]


def _print_container_logs(docker: str, container_id: str) -> None:
    """Fetch a finite log excerpt; unavailable logs do not conceal the exit state."""
    print(f"Reading final converter logs: {container_id[:12]}", flush=True)
    try:
        logs = _docker_text([docker, "logs", "--tail", "80", container_id],
                            f"Could not read converter logs for {container_id}.", include_stderr=True)
        if logs:
            print(logs[-16000:], flush=True)
    except (OSError, RuntimeError) as error:
        print(f"Converter log warning: {error}", file=sys.stderr, flush=True)


def remove_completed_container(docker: str, container_id: str) -> None:
    """Remove only the caller's completed container after output validation."""
    try:
        _docker_text([docker, "rm", container_id], f"Could not remove completed converter container {container_id}.")
    except (OSError, RuntimeError) as error:
        print(f"Cleanup warning: {error} Output files have been retained.", file=sys.stderr, flush=True)


def run_conversion(command: list[str]) -> str:
    """Create, start, and poll an owned container; return its ID after exit code 0.

    Callers validate the output before remove_completed_container. Failed or
    interrupted containers are retained for inspection, with a bounded stop
    attempt if startup was requested. No Docker attach or wait API is used.
    """
    if len(command) < 2 or command[1] != "create":
        raise ValueError("Conversion requires an explicit Docker create command.")
    docker = command[0]
    name = "axis-face-dlpu-" + secrets.token_hex(8)
    create_command = command[:2] + ["--name", name] + command[2:]
    container_id = ""
    start_requested = False
    completed = False
    logs_printed = False
    print(f"Creating converter container: {name}", flush=True)
    try:
        identity = _docker_text(create_command, f"Could not create converter container {name}.")
        if len(identity) != 64 or any(character not in "0123456789abcdef" for character in identity):
            raise RuntimeError(f"Docker returned an invalid container ID. Check container {name} in Docker Desktop.")
        container_id = identity
        print(f"Starting converter container: {name} ({container_id[:12]})", flush=True)
        start_requested = True
        _docker_text([docker, "start", container_id], f"Could not start converter container {name}.")
        began = time.monotonic()
        next_progress = began
        while True:
            response = _docker_text([docker, "inspect", "--format", "{{json .State}}", container_id],
                                    f"Could not read converter state for {name}.")
            state = json.loads(response)
            if not isinstance(state, dict):
                raise RuntimeError(f"Docker returned an invalid state for {name}.")
            status = state.get("Status")
            elapsed = time.monotonic() - began
            if status == "exited":
                completed = True
                break
            if status not in ("created", "running"):
                raise RuntimeError(f"Converter container {name} cannot continue: state={status!r}.")
            if status == "created" and elapsed >= DOCKER_TIMEOUT_SECONDS:
                raise RuntimeError(f"Converter container {name} has not started after {DOCKER_TIMEOUT_SECONDS} seconds.")
            if elapsed >= CONVERSION_TIMEOUT_SECONDS:
                raise RuntimeError(f"Converter container {name} exceeded the {CONVERSION_TIMEOUT_SECONDS // 60}-minute conversion limit.")
            if time.monotonic() >= next_progress:
                print(f"Converter status: {status}; elapsed {int(elapsed)} seconds. Waiting for completion.", flush=True)
                next_progress = time.monotonic() + PROGRESS_INTERVAL_SECONDS
            time.sleep(POLL_INTERVAL_SECONDS)
        logs_printed = True
        _print_container_logs(docker, container_id)
        started = state.get("StartedAt")
        if (state.get("Running") is not False or type(state.get("ExitCode")) is not int
                or state["ExitCode"] != 0 or state.get("OOMKilled") or state.get("Error")
                or not isinstance(started, str) or not started or started.startswith("0001-")):
            raise RuntimeError(f"Converter container {name} did not finish successfully: exit={state.get('ExitCode')!r}, "
                               f"OOMKilled={state.get('OOMKilled')!r}, error={state.get('Error')!r}.")
        return container_id
    except (Exception, KeyboardInterrupt):
        if container_id:
            if start_requested and not completed:
                print(f"Stopping this converter container: {name}", file=sys.stderr, flush=True)
                try:
                    _docker_text([docker, "stop", "--time", "5", container_id],
                                 f"Could not stop converter container {name}.")
                except (OSError, RuntimeError) as error:
                    print(f"Stop warning: {error}", file=sys.stderr, flush=True)
            if not logs_printed:
                _print_container_logs(docker, container_id)
            print(f"Container retained for diagnosis: {name} ({container_id[:12]}). Output files were not removed.",
                  file=sys.stderr, flush=True)
        raise


def native_environment() -> dict[str, str]:
    """Keep native preparation isolated without changing the user's environment."""
    environment = os.environ.copy()
    for variable in ("PYLAUNCHER_ALLOW_INSTALL", "PYLAUNCHER_ALWAYS_INSTALL", "PYTHONHOME", "PYTHONPATH"):
        environment.pop(variable, None)
    environment.update(PYTHON_MANAGER_AUTOMATIC_INSTALL="false", PYTHONNOUSERSITE="1",
                       PYTHONUNBUFFERED="1", PYTHONDONTWRITEBYTECODE="1", PIP_CONFIG_FILE=os.devnull)
    return environment


def _python_info(command: list[str]) -> dict:
    result = subprocess.run(command + ["-I", "-c", PYTHON_PROBE], check=True,
                            capture_output=True, text=True, encoding="utf-8", errors="replace",
                            timeout=15, env=native_environment())
    info = json.loads(result.stdout)
    if (not isinstance(info, dict) or info.get("version") != [3, 12]
            or info.get("implementation") != "CPython" or info.get("bits") != 64
            or (sys.platform == "win32" and info.get("platform") != "win-amd64")):
        raise ValueError("The selected interpreter is not 64-bit CPython 3.12.")
    return info


def find_native_python(requested: Path | None = None) -> str:
    """Select an already installed 64-bit CPython 3.12; never install a runtime."""
    if requested is not None:
        candidates = [[str(Path(requested).expanduser().absolute())]]
    else:
        candidates = [[sys.executable]]
        launcher = shutil.which("py")
        if launcher:
            candidates.append([launcher, "-3.12"])
    for command in candidates:
        try:
            info = _python_info(command)
            executable = Path(info["executable"])
            if executable.is_file():
                return str(executable)
        except (OSError, ValueError, KeyError, subprocess.SubprocessError):
            continue
    raise RuntimeError("Native preparation requires an installed 64-bit Python 3.12. "
                       "Install the Python 3.12 x64 runtime from python.org, reopen PowerShell, "
                       "then retry with --native. If it is installed elsewhere, use --native --python312 PATH_TO_PYTHON_EXE. "
                       "No Python runtime was installed automatically.")


def _run_native_step(command: list[str], phase: str, timeout: int) -> None:
    """Stream both output channels, report progress, and stop only this child."""
    print(f"{phase}...", flush=True)
    began = time.monotonic()
    process = subprocess.Popen(command, env=native_environment())
    try:
        while True:
            remaining = timeout - (time.monotonic() - began)
            if remaining <= 0:
                raise RuntimeError(f"{phase} exceeded its {timeout // 60}-minute limit.")
            try:
                code = process.wait(timeout=min(PROGRESS_INTERVAL_SECONDS, remaining))
                break
            except subprocess.TimeoutExpired:
                print(f"{phase}: still running ({int(time.monotonic() - began)} seconds).", flush=True)
        if code != 0:
            raise RuntimeError(f"{phase} failed with exit code {code}. Read the error above; no candidate has been accepted.")
    except (Exception, KeyboardInterrupt):
        if process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=5)
        raise


def prepare_native_environment(project_root: Path, requested: Path | None = None) -> Path:
    """Install the unchanged conversion requirements only in a dedicated venv."""
    python = find_native_python(requested)
    print(f"Using native Python 3.12: {python}", flush=True)
    requirements = _plain_path(Path(project_root) / "tools/artpec9/requirements.txt")
    digest = hashlib.sha256(requirements.read_bytes()).hexdigest()[:16]
    cache_root = Path(os.environ["LOCALAPPDATA"]) if os.environ.get("LOCALAPPDATA") else Path.home() / ".cache"
    environment = _plain_path(cache_root / "AxisFaceLab" / ("converter-py312-" + digest))
    environment.parent.mkdir(parents=True, exist_ok=True)
    _run_native_step([python, "-I", "-m", "venv", str(environment)], "Preparing the isolated Python environment", 5 * 60)
    virtual_python = environment / ("Scripts/python.exe" if sys.platform == "win32" else "bin/python")
    info = _python_info([str(virtual_python)])
    configuration = (environment / "pyvenv.cfg").read_text(encoding="utf-8")
    settings = dict(line.split("=", 1) for line in configuration.splitlines() if "=" in line)
    settings = {key.strip().lower(): value.strip().lower() for key, value in settings.items()}
    if (Path(info["prefix"]).resolve() != environment.resolve()
            or Path(info["prefix"]).resolve() == Path(info["base_prefix"]).resolve()
            or settings.get("include-system-site-packages") != "false"):
        raise RuntimeError("The native preparation environment is not an isolated virtual environment. Dependencies were not installed.")
    print(f"Native preparation environment: {environment}", flush=True)
    _run_native_step([str(virtual_python), "-I", "-m", "pip", "--isolated", "--require-virtualenv",
                      "--disable-pip-version-check", "install", "--no-input", "--only-binary=:all:",
                      "-r", str(requirements)], "Installing pinned conversion dependencies", 60 * 60)
    return virtual_python


def run_native_conversion(command: list[str]) -> None:
    """Run the existing converter locally; it reads images and does not upload them."""
    _run_native_step(command, "Native model conversion", CONVERSION_TIMEOUT_SECONDS)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--calibration-dir", type=Path,
                        help="local image folder; default: newest completed collection under project private/")
    parser.add_argument("--output-dir", type=Path,
                        help="new candidate folder; default: a unique folder under private/dlpu-candidate/")
    parser.add_argument("--native", action="store_true",
                        help="use an isolated local Python 3.12 environment instead of Docker")
    parser.add_argument("--python312", type=Path,
                        help="existing 64-bit Python 3.12 executable (requires --native)")
    args = parser.parse_args(argv)
    if args.python312 is not None and not args.native:
        parser.error("--python312 requires --native")
    try:
        calibration = select_calibration(PROJECT_ROOT, args.calibration_dir)
        count = validate_images(calibration)
        print(f"Selected calibration folder: {calibration}", flush=True)
        print(f"Found {count} images with at least 100 distinct files. Scene variety still needs review.", flush=True)
        requested_output = args.output_dir
        if requested_output is None:
            name = "yunet-" + datetime.now().strftime("%Y%m%d-%H%M%S") + "-" + secrets.token_hex(3)
            requested_output = PROJECT_ROOT / "private" / "dlpu-candidate" / name
        elif not requested_output.is_absolute():
            requested_output = PROJECT_ROOT / requested_output
        output = validate_output(requested_output, calibration)
        if args.native:
            native_python = prepare_native_environment(PROJECT_ROOT, args.python312)
        else:
            docker = check_docker()
            print(f"Using Docker CLI: {docker}", flush=True)
        models = _plain_path(PROJECT_ROOT / "models")
        _plain_path(models / MODEL_FILENAME)
        model = _plain_path(ensure_model(models, "yunet"))
        if not args.native:
            with tempfile.TemporaryDirectory(prefix="face-lab-converter-") as temporary:
                context = Path(temporary) / "context"
                tag = create_context(context, PROJECT_ROOT)
                print("Preparing the cached Linux Python 3.12 converter image. The first build downloads dependencies.", flush=True)
                subprocess.run([docker, "build", "--platform=linux/amd64", "--tag", tag, str(context)],
                               check=True, env=docker_environment(docker), timeout=60 * 60)
        output = validate_output(output, calibration)
        output.mkdir(parents=True, exist_ok=False)
        container_id = None
        if args.native:
            print("Converting the local calibration images. The converter does not upload images.", flush=True)
            run_native_conversion([str(native_python), str(PROJECT_ROOT / "tools/artpec9/prepare_models.py"),
                                   "--kind", "yunet", "--model", str(model),
                                   "--calibration-dir", str(calibration), "--output", str(output)])
        else:
            print("Converting locally with networking disabled; calibration images are read-only.", flush=True)
            command = conversion_command(tag, model, calibration, output)
            command[0] = docker
            container_id = run_conversion(command)
        try:
            validate_dlpu_candidate(output)
        except (Exception, KeyboardInterrupt):
            detail = f" Container retained: {container_id}." if container_id else ""
            print(f"Candidate validation did not complete.{detail} Output: {output}",
                  file=sys.stderr, flush=True)
            raise
        if container_id:
            remove_completed_container(docker, container_id)
        print(f"DLPU candidate preparation complete: {output}", flush=True)
        print("Created yunet_candidate_int8.tflite, yunet_candidate_report.json and yunet_runtime.json.", flush=True)
        print("Host conversion checks passed. Camera DLPU loading, accuracy and performance are not yet verified.", flush=True)
        return 0
    except KeyboardInterrupt:
        print("Preparation interrupted. Existing photos were not changed; any partial output remains in its new folder.", file=sys.stderr)
        return 130
    except subprocess.CalledProcessError as error:
        print(f"Preparation failed: a preparation process exited with code {error.returncode}. Check the error lines above. No candidate has been accepted.", file=sys.stderr)
    except subprocess.TimeoutExpired:
        print("Preparation failed: a preparation process exceeded its time limit. No candidate has been accepted.", file=sys.stderr)
    except (OSError, ValueError, RuntimeError) as error:
        print(f"Preparation failed: {error}", file=sys.stderr)
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
