"""Exercise local DLPU preparation boundaries without Docker or private photos."""

import contextlib
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import prepare_dlpu as preparation


def image_files(directory: Path, count: int = 100, *, distinct: bool = True) -> None:
    directory.mkdir(parents=True, exist_ok=True)
    for index in range(count):
        # These are byte-uniqueness fixtures, not real images. The converter
        # separately decodes images and performs actual numerical checks.
        data = f"synthetic fixture {index if distinct else 0}".encode()
        (directory / f"scene_{index:04d}.jpg").write_bytes(data)


def collection(directory: Path, *, completed=True, saved_count=100, modified=1000) -> Path:
    image_files(directory, saved_count)
    report = directory / "collection_report.json"
    report.write_text(json.dumps({"completed": completed, "saved_count": saved_count}), encoding="utf-8")
    os.utime(report, (modified, modified))
    return directory


def container_state(status="exited", exit_code=0, *, started=True):
    return {"Status": status, "Running": status == "running", "ExitCode": exit_code,
            "OOMKilled": False, "Error": "",
            "StartedAt": "2026-12-12T01:00:00Z" if started else "0001-01-01T00:00:00Z"}


class PreparationTests(unittest.TestCase):
    def test_default_selects_latest_completed_collection_not_newer_failed_attempt(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            collection(root / "private/calibration-old", modified=1000)
            expected = collection(root / "private/calibration-good", modified=2000)
            collection(root / "private/calibration-failed", completed=False, saved_count=4, modified=3000)
            broken = root / "private/calibration-broken"
            broken.mkdir()
            (broken / "collection_report.json").write_text("not JSON", encoding="utf-8")
            self.assertEqual(preparation.select_calibration(root), expected.resolve())

    def test_missing_completed_collection_is_an_actionable_failure(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            collection(root / "private/calibration-failed", completed=False, saved_count=4)
            with self.assertRaises((ValueError, RuntimeError)):
                preparation.select_calibration(root)

    def test_image_count_and_duplicate_gate_do_not_accept_renamed_copies(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            image_files(root / "too-few", 99)
            image_files(root / "duplicates", 100, distinct=False)
            image_files(root / "valid", 100)
            for folder in ("too-few", "duplicates"):
                with self.subTest(folder=folder), self.assertRaises(ValueError):
                    preparation.validate_images(root / folder)
            self.assertEqual(preparation.validate_images(root / "valid"), 100)

    def test_symlink_cannot_expand_the_calibration_mount_to_unrelated_files(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            image_files(root / "calibration", 100)
            secret = root / "unrelated.jpg"
            secret.write_bytes(b"private unrelated content")
            (root / "calibration/linked.jpg").symlink_to(secret)
            with self.assertRaises(ValueError):
                preparation.validate_images(root / "calibration")

    def test_outputs_never_reuse_old_candidate_or_write_inside_calibration(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source = root / "calibration"
            source.mkdir()
            previous = root / "previous"
            previous.mkdir()
            sentinel = previous / "yunet_candidate_int8.tflite"
            sentinel.write_bytes(b"previous valid candidate must survive")
            for output in (source, source / "nested/output", previous):
                with self.subTest(output=output), self.assertRaises(ValueError):
                    preparation.validate_output(output, source)
            new_output = root / "private/new-candidate"
            self.assertEqual(preparation.validate_output(new_output, source), new_output.resolve())
            self.assertFalse(new_output.exists(), "Validation must not create a candidate directory")
            self.assertEqual(sentinel.read_bytes(), b"previous valid candidate must survive")

    def test_context_contains_only_explicit_public_conversion_inputs(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary) / "project"
            tool_directory = root / "tools/artpec9"
            tool_directory.mkdir(parents=True)
            expected_names = {"prepare_models.py", "runtime_contract.py", "requirements.txt", "Dockerfile"}
            for filename in expected_names - {"Dockerfile"}:
                (tool_directory / filename).write_text("public conversion fixture\n", encoding="utf-8")
            (tool_directory / "unlisted.txt").write_text("must not be copied", encoding="utf-8")
            collection(root / "private/calibration", saved_count=100)
            (root / "private/gallery.json").write_text('{"people":["private identity"]}', encoding="utf-8")
            context = Path(temporary) / "context"
            context.mkdir()
            tag = preparation.create_context(context, root)
            copied = [path for path in context.rglob("*") if path.is_file()]
            self.assertEqual({path.name for path in copied}, expected_names)
            self.assertEqual(len(copied), len(expected_names))
            combined = b"\n".join(path.read_bytes() for path in copied)
            self.assertNotIn(b"private identity", combined)
            self.assertNotIn(b"synthetic fixture", combined)
            self.assertNotIn(b"must not be copied", combined)
            self.assertTrue(tag.startswith("axis-face-dlpu-converter:"))

    def test_conversion_is_offline_and_inputs_are_read_only_with_spaces_preserved(self):
        with tempfile.TemporaryDirectory(prefix="dlpu space ") as temporary:
            root = Path(temporary)
            model = root / "public model.onnx"
            calibration = root / "private scene images"
            output = root / "new model output"
            model.write_bytes(b"public model fixture")
            calibration.mkdir()
            output.mkdir()
            command = preparation.conversion_command("axis-face-dlpu-converter:test", model, calibration, output)
            self.assertIsInstance(command, list)
            self.assertEqual(command[command.index("--network") + 1], "none")
            self.assertEqual(command[command.index("--platform") + 1], "linux/amd64")
            self.assertEqual(command[1], "create")
            self.assertNotIn("--rm", command)
            self.assertIn("--pull=never", command)
            mounts = [command[index + 1] for index, value in enumerate(command) if value == "--mount"]
            self.assertEqual(len(mounts), 3)
            for source in (model, calibration, output):
                matching = [value for value in mounts if f"source={source}" in value or f"src={source}" in value]
                self.assertEqual(len(matching), 1, f"Source path was split, omitted, or mounted more than once: {source}")
                readonly = "readonly" in matching[0].split(",") or "ro" in matching[0].split(",")
                self.assertEqual(readonly, source != output)
            self.assertNotIn("--privileged", command)
            self.assertNotIn("--network=host", command)

    def test_ambiguous_comma_in_bind_source_fails_before_docker(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            with self.assertRaises(ValueError):
                preparation.conversion_command("axis-face-dlpu-converter:test", root / "model.onnx", root / "photos,other", root / "output")

    def test_only_local_docker_endpoints_are_accepted(self):
        for endpoint in ("unix:///var/run/docker.sock", "npipe:////./pipe/dockerDesktopLinuxEngine"):
            with self.subTest(endpoint=endpoint):
                self.assertTrue(preparation.local_docker_endpoint(endpoint))
        for endpoint in ("tcp://remote.example:2376", "ssh://remote.example", "https://remote.example", "npipe:////remote/pipe/docker_engine", ""):
            with self.subTest(endpoint=endpoint):
                self.assertFalse(preparation.local_docker_endpoint(endpoint))

    def test_docker_cli_on_path_takes_precedence_over_desktop_installations(self):
        with mock.patch.object(preparation.shutil, "which", return_value="selected-docker"), \
                mock.patch.object(preparation.sys, "platform", "win32"), \
                mock.patch.object(preparation.Path, "is_file") as is_file:
            self.assertEqual(preparation.find_docker_executable(), "selected-docker")
            is_file.assert_not_called()

    def test_windows_finds_all_user_docker_cli_without_path(self):
        with tempfile.TemporaryDirectory(prefix="Docker installation ") as temporary:
            root = Path(temporary)
            executable = root / "Docker/Docker/resources/bin/docker.exe"
            executable.parent.mkdir(parents=True)
            executable.write_bytes(b"fixture CLI")
            for variable in ("ProgramW6432", "ProgramFiles"):
                with self.subTest(variable=variable), \
                        mock.patch.object(preparation.shutil, "which", return_value=None), \
                        mock.patch.object(preparation.sys, "platform", "win32"), \
                        mock.patch.dict(os.environ, {variable: str(root)}, clear=True):
                    self.assertEqual(preparation.find_docker_executable(), str(executable))

    def test_windows_finds_per_user_docker_cli_without_path(self):
        with tempfile.TemporaryDirectory(prefix="Docker user installation ") as temporary:
            root = Path(temporary)
            executable = root / "Programs/DockerDesktop/resources/bin/docker.exe"
            executable.parent.mkdir(parents=True)
            executable.write_bytes(b"fixture CLI")
            with mock.patch.object(preparation.shutil, "which", return_value=None), \
                    mock.patch.object(preparation.sys, "platform", "win32"), \
                    mock.patch.dict(os.environ, {"LOCALAPPDATA": str(root)}, clear=True):
                self.assertEqual(preparation.find_docker_executable(), str(executable))

    def test_missing_windows_cli_has_terminal_and_custom_install_guidance(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            # A directory named docker.exe is not an executable file.
            (root / "Docker/Docker/resources/bin/docker.exe").mkdir(parents=True)
            with mock.patch.object(preparation.shutil, "which", return_value=None), \
                    mock.patch.object(preparation.sys, "platform", "win32"), \
                    mock.patch.dict(os.environ, {"ProgramW6432": str(root), "ProgramFiles": str(root),
                                                 "LOCALAPPDATA": str(root)}, clear=True), \
                    mock.patch.object(preparation.subprocess, "run") as run:
                with self.assertRaises(RuntimeError) as error:
                    preparation.check_docker()
                self.assertIn("may already be installed", str(error.exception))
                self.assertIn("reopen PowerShell", str(error.exception))
                self.assertIn("custom Docker Desktop installation", str(error.exception))
                run.assert_not_called()

    def test_non_windows_does_not_probe_desktop_installation_paths(self):
        with mock.patch.object(preparation.shutil, "which", return_value=None), \
                mock.patch.object(preparation.sys, "platform", "linux"), \
                mock.patch.object(preparation.Path, "is_file") as is_file, \
                mock.patch.dict(os.environ, {"ProgramFiles": "irrelevant", "LOCALAPPDATA": "irrelevant"}, clear=True):
            with self.assertRaises(RuntimeError):
                preparation.find_docker_executable()
            is_file.assert_not_called()

    def test_docker_cli_directory_is_available_only_to_child_processes(self):
        with tempfile.TemporaryDirectory(prefix="Docker tools ") as temporary:
            executable = Path(temporary) / "bin/docker.exe"
            parent_environment = {"PATH": "original-search-path", "KEEP_THIS_VALUE": "unchanged"}
            result = subprocess.CompletedProcess([], 0, stdout="linux", stderr="")
            with mock.patch.dict(os.environ, parent_environment, clear=True), \
                    mock.patch.object(preparation.subprocess, "run", return_value=result) as run:
                self.assertEqual(preparation._docker_text([str(executable), "info"], "failure"), "linux")
                child_environment = run.call_args.kwargs["env"]
                self.assertEqual(child_environment["PATH"], str(executable.parent) + os.pathsep + "original-search-path")
                self.assertEqual(child_environment["KEEP_THIS_VALUE"], "unchanged")
                self.assertEqual(dict(os.environ), parent_environment)

    def test_remote_docker_host_is_rejected_before_contacting_the_engine(self):
        for endpoint in ("tcp://remote.example:2376", "ssh://remote.example"):
            with self.subTest(endpoint=endpoint), \
                    mock.patch.dict(os.environ, {"DOCKER_HOST": endpoint}, clear=True), \
                    mock.patch.object(preparation.shutil, "which", return_value="docker"), \
                    mock.patch.object(preparation.subprocess, "run") as run:
                with self.assertRaises((ValueError, RuntimeError)):
                    preparation.check_docker()
                self.assertFalse(any("info" in call.args[0] for call in run.call_args_list))

    def test_remote_context_is_rejected_before_engine_info(self):
        commands = []

        def docker_metadata(command, **kwargs):
            commands.append(command)
            value = "remote-context" if "show" in command else "ssh://remote.example"
            return subprocess.CompletedProcess(command, 0, stdout=value, stderr="")

        with mock.patch.dict(os.environ, {}, clear=True), \
                mock.patch.object(preparation.shutil, "which", return_value="docker"), \
                mock.patch.object(preparation.subprocess, "run", side_effect=docker_metadata):
            with self.assertRaises((ValueError, RuntimeError)):
                preparation.check_docker()
        self.assertFalse(any("info" in command for command in commands))

    def test_local_linux_engine_works_and_windows_engine_is_rejected(self):
        for endpoint, operating_system, allowed in (
            ("unix:///var/run/docker.sock", "linux", True),
            ("npipe:////./pipe/dockerDesktopLinuxEngine", "linux", True),
            ("npipe:////./pipe/docker_engine", "windows", False),
        ):
            def docker_metadata(command, **kwargs):
                if "info" in command:
                    value = operating_system
                elif "show" in command:
                    value = "desktop-linux"
                else:
                    value = endpoint
                return subprocess.CompletedProcess(command, 0, stdout=value, stderr="")

            with self.subTest(endpoint=endpoint, operating_system=operating_system), \
                    mock.patch.dict(os.environ, {}, clear=True), \
                    mock.patch.object(preparation.shutil, "which", return_value="docker"), \
                    mock.patch.object(preparation.subprocess, "run", side_effect=docker_metadata):
                if allowed:
                    self.assertEqual(preparation.check_docker(), "docker")
                else:
                    with self.assertRaises((ValueError, RuntimeError)):
                        preparation.check_docker()

    def test_failed_container_cannot_be_reported_as_a_successful_candidate(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            tool_directory = root / "tools/artpec9"
            tool_directory.mkdir(parents=True)
            for filename in ("prepare_models.py", "runtime_contract.py", "requirements.txt"):
                (tool_directory / filename).write_text("public fixture\n", encoding="utf-8")
            calibration = collection(root / "private/calibration-done")
            output = root / "private/dlpu-candidate/new-run"
            model = root / "model.onnx"
            model.write_bytes(b"public model fixture")
            commands = []

            def docker_run(command, **kwargs):
                commands.append((command, kwargs))
                if command[1] == "create":
                    text = "a" * 64
                elif command[1] == "inspect":
                    text = json.dumps(container_state(exit_code=23))
                else:
                    text = ""
                return subprocess.CompletedProcess(command, 0, stdout=text, stderr="")

            stdout, stderr = io.StringIO(), io.StringIO()
            with mock.patch.object(preparation, "PROJECT_ROOT", root), \
                    mock.patch.object(preparation, "check_docker", return_value="docker"), \
                    mock.patch.object(preparation, "ensure_model", return_value=model), \
                    mock.patch.object(preparation, "validate_dlpu_candidate") as validate, \
                    mock.patch.object(preparation.subprocess, "run", side_effect=docker_run), \
                    contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
                result = preparation.main(["--calibration-dir", str(calibration), "--output-dir", str(output)])
            self.assertNotEqual(result, 0)
            validate.assert_not_called()
            self.assertNotIn("preparation complete", stdout.getvalue().lower())
            self.assertNotIn("Host conversion checks passed", stdout.getvalue())
            self.assertTrue(stderr.getvalue().strip())
            self.assertTrue(any(command[1] == "start" for command, _ in commands))
            self.assertFalse(any(command[1] in ("run", "attach", "wait", "rm") for command, _ in commands))
            self.assertTrue(all(not options.get("shell", False) for _, options in commands))
            self.assertEqual(len(list(calibration.glob("scene_*.jpg"))), 100)

    def test_lifecycle_uses_bounded_create_start_inspect_calls_and_finite_logs(self):
        identity = "b" * 64
        commands = []
        states = iter((container_state("running"), container_state()))

        def docker_call(command, **kwargs):
            commands.append((command, kwargs))
            action = command[1]
            if action == "create":
                value = identity
            elif action == "inspect":
                value = json.dumps(next(states))
            else:
                value = "conversion output" if action == "logs" else ""
            return subprocess.CompletedProcess(command, 0, stdout=value,
                                               stderr="converter diagnostic" if action == "logs" else "")

        output = io.StringIO()
        with mock.patch.object(preparation.subprocess, "run", side_effect=docker_call), \
                mock.patch.object(preparation.time, "sleep"), contextlib.redirect_stdout(output):
            self.assertEqual(preparation.run_conversion(["docker", "create", "fixture-image"]), identity)
        actions = [command[1] for command, _ in commands]
        self.assertEqual(actions, ["create", "start", "inspect", "inspect", "logs"])
        self.assertIn("--name", commands[0][0])
        self.assertIn("--tail", commands[-1][0])
        self.assertFalse(any("--follow" in command or "-f" in command for command, _ in commands))
        self.assertTrue(all(0 < options["timeout"] < 60 for _, options in commands))
        self.assertIn("Converter status: running", output.getvalue())
        self.assertIn("converter diagnostic", output.getvalue(), "Container stderr must be visible in the finite log excerpt")

    def test_start_timeout_stops_only_owned_container_and_preserves_it(self):
        identity = "c" * 64
        commands = []

        def docker_call(command, **kwargs):
            commands.append(command)
            if command[1] == "start":
                raise subprocess.TimeoutExpired(command, kwargs["timeout"])
            return subprocess.CompletedProcess(command, 0, stdout=identity if command[1] == "create" else "", stderr="")

        with mock.patch.object(preparation.subprocess, "run", side_effect=docker_call), \
                contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaisesRegex(RuntimeError, "Could not start.*45 seconds"):
                preparation.run_conversion(["docker", "create", "fixture-image"])
        self.assertEqual([command[1] for command in commands], ["create", "start", "stop", "logs"])
        self.assertEqual(commands[2][-1], identity)
        self.assertNotIn("rm", [command[1] for command in commands])

    def test_created_state_with_default_zero_exit_code_is_never_success(self):
        identity = "d" * 64
        commands = []

        def docker_call(command, **kwargs):
            commands.append(command)
            value = identity if command[1] == "create" else ""
            if command[1] == "inspect":
                value = json.dumps(container_state("created", started=False))
            return subprocess.CompletedProcess(command, 0, stdout=value, stderr="")

        with mock.patch.object(preparation.subprocess, "run", side_effect=docker_call), \
                mock.patch.object(preparation, "DOCKER_TIMEOUT_SECONDS", 0.01), \
                mock.patch.object(preparation.time, "monotonic", side_effect=[0, 1]), \
                contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaisesRegex(RuntimeError, "has not started"):
                preparation.run_conversion(["docker", "create", "fixture-image"])
        self.assertIn("stop", [command[1] for command in commands])
        self.assertNotIn("rm", [command[1] for command in commands])

    def test_interrupt_stops_owned_conversion_and_retains_container(self):
        identity = "e" * 64
        commands = []

        def docker_call(command, **kwargs):
            commands.append(command)
            if command[1] == "inspect":
                raise KeyboardInterrupt
            return subprocess.CompletedProcess(command, 0, stdout=identity if command[1] == "create" else "", stderr="")

        with mock.patch.object(preparation.subprocess, "run", side_effect=docker_call), \
                contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaises(KeyboardInterrupt):
                preparation.run_conversion(["docker", "create", "fixture-image"])
        self.assertEqual([command[1] for command in commands], ["create", "start", "inspect", "stop", "logs"])
        self.assertTrue(all(command[-1] == identity for command in commands[1:]))

    def test_main_validates_candidate_before_removing_completed_container(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            calibration = collection(root / "private/calibration-done")
            model = root / "model.onnx"
            model.write_bytes(b"public model fixture")
            order = []
            identity = "f" * 64

            def validate(output):
                order.append("validate")
                if output.name == "bad":
                    raise ValueError("Candidate validation failed")

            for name, expected_result in (("good", 0), ("bad", 1)):
                order.clear()
                with self.subTest(name=name), \
                        mock.patch.object(preparation, "PROJECT_ROOT", root), \
                        mock.patch.object(preparation, "check_docker", return_value="docker"), \
                        mock.patch.object(preparation, "ensure_model", return_value=model), \
                        mock.patch.object(preparation, "create_context", return_value="fixture-image"), \
                        mock.patch.object(preparation.subprocess, "run"), \
                        mock.patch.object(preparation, "run_conversion", return_value=identity), \
                        mock.patch.object(preparation, "validate_dlpu_candidate", side_effect=validate), \
                        mock.patch.object(preparation, "remove_completed_container", side_effect=lambda *args: order.append("remove")), \
                        contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                    result = preparation.main(["--calibration-dir", str(calibration), "--output-dir", str(root / name)])
                self.assertEqual(result, expected_result)
                self.assertEqual(order, ["validate", "remove"] if name == "good" else ["validate"])

    def test_native_python_discovery_uses_installed_312_without_auto_install(self):
        with tempfile.TemporaryDirectory() as temporary:
            executable = Path(temporary) / "Python312/python.exe"
            executable.parent.mkdir()
            executable.write_bytes(b"interpreter fixture")
            calls = []
            parent = {"PYLAUNCHER_ALLOW_INSTALL": "1", "PYLAUNCHER_ALWAYS_INSTALL": "1",
                      "PYTHON_MANAGER_AUTOMATIC_INSTALL": "true", "PYTHONPATH": "unrelated"}

            def probe(command, **options):
                calls.append((command, options))
                version = [3, 12] if command[:2] == ["py.exe", "-3.12"] else [3, 14]
                result = {"version": version, "implementation": "CPython", "bits": 64,
                          "platform": "win-amd64", "executable": str(executable), "prefix": str(executable.parent),
                          "base_prefix": str(executable.parent)}
                return subprocess.CompletedProcess(command, 0, stdout=json.dumps(result), stderr="")

            with mock.patch.dict(os.environ, parent, clear=True), \
                    mock.patch.object(preparation.shutil, "which", return_value="py.exe"), \
                    mock.patch.object(preparation.subprocess, "run", side_effect=probe):
                self.assertEqual(preparation.find_native_python(), str(executable))
                self.assertEqual(dict(os.environ), parent)
            self.assertEqual(len(calls), 2)
            for command, options in calls:
                self.assertNotIn("exec", command)
                self.assertLess(options["timeout"], 60)
                self.assertEqual(options["env"]["PYTHON_MANAGER_AUTOMATIC_INSTALL"], "false")
                self.assertNotIn("PYLAUNCHER_ALLOW_INSTALL", options["env"])
                self.assertNotIn("PYLAUNCHER_ALWAYS_INSTALL", options["env"])
                self.assertNotIn("PYTHONPATH", options["env"])

    def test_native_rejects_wrong_python_version_architecture_or_implementation(self):
        for version, bits, implementation, architecture in (([3, 14], 64, "CPython", "win-amd64"),
                                                            ([3, 12], 32, "CPython", "win32"),
                                                            ([3, 12], 64, "PyPy", "win-amd64"),
                                                            ([3, 12], 64, "CPython", "win-arm64")):
            response = {"version": version, "bits": bits, "implementation": implementation, "platform": architecture}
            with self.subTest(version=version, bits=bits, implementation=implementation, architecture=architecture), \
                    mock.patch.object(preparation.sys, "platform", "win32"), \
                    mock.patch.object(preparation.subprocess, "run", return_value=subprocess.CompletedProcess(
                        [], 0, stdout=json.dumps(response), stderr="")):
                with self.assertRaisesRegex(RuntimeError, "Install the Python 3.12 x64 runtime"):
                    preparation.find_native_python(Path("explicit-python.exe"))

    def test_native_dependencies_only_install_into_verified_isolated_venv(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            requirements = root / "project/tools/artpec9/requirements.txt"
            requirements.parent.mkdir(parents=True)
            requirements.write_text("tensorflow-cpu==2.19.0\n", encoding="utf-8")
            steps = []
            state = {}

            def step(command, phase, timeout):
                steps.append(command)
                if "venv" in command:
                    folder = Path(command[-1])
                    folder.mkdir(parents=True, exist_ok=True)
                    (folder / "pyvenv.cfg").write_text("include-system-site-packages = false\n", encoding="utf-8")
                    state["folder"] = folder

            def info(command):
                return {"prefix": str(state["folder"]), "base_prefix": str(root / "base")}

            with mock.patch.dict(os.environ, {"LOCALAPPDATA": str(root / "local")}), \
                    mock.patch.object(preparation.sys, "platform", "win32"), \
                    mock.patch.object(preparation, "find_native_python", return_value="base-python312.exe"), \
                    mock.patch.object(preparation, "_run_native_step", side_effect=step), \
                    mock.patch.object(preparation, "_python_info", side_effect=info), \
                    contextlib.redirect_stdout(io.StringIO()):
                executable = preparation.prepare_native_environment(root / "project")
            self.assertEqual(executable, state["folder"] / "Scripts/python.exe")
            pip = steps[1]
            self.assertEqual(pip[0], str(executable))
            self.assertEqual(pip[pip.index("-r") + 1], str(requirements))
            self.assertIn("--isolated", pip)
            self.assertIn("--require-virtualenv", pip)
            self.assertIn("--only-binary=:all:", pip)
            self.assertNotIn("--user", pip)

    def test_native_nonisolated_environment_is_rejected_before_pip(self):
        for shared_prefix, system_packages in ((True, False), (False, True)):
            with self.subTest(shared_prefix=shared_prefix, system_packages=system_packages), \
                    tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                requirements = root / "tools/artpec9/requirements.txt"
                requirements.parent.mkdir(parents=True)
                requirements.write_text("numpy==2.1.3\n", encoding="utf-8")
                steps = []
                state = {}

                def step(command, phase, timeout):
                    steps.append(command)
                    folder = Path(command[-1])
                    folder.mkdir(parents=True, exist_ok=True)
                    (folder / "pyvenv.cfg").write_text(f"include-system-site-packages = {str(system_packages).lower()}\n", encoding="utf-8")
                    state["folder"] = folder

                def info(command):
                    return {"prefix": str(state["folder"]),
                            "base_prefix": str(state["folder"] if shared_prefix else root / "base")}

                with mock.patch.dict(os.environ, {"LOCALAPPDATA": str(root / "local")}), \
                        mock.patch.object(preparation, "find_native_python", return_value="base-python312.exe"), \
                        mock.patch.object(preparation, "_run_native_step", side_effect=step), \
                        mock.patch.object(preparation, "_python_info", side_effect=info), \
                        contextlib.redirect_stdout(io.StringIO()):
                    with self.assertRaisesRegex(RuntimeError, "not an isolated virtual environment"):
                        preparation.prepare_native_environment(root)
                self.assertEqual(len(steps), 1, "An invalid environment must never receive a pip installation")

    def test_native_runner_reports_progress_and_inherits_both_output_streams(self):
        process = mock.Mock()
        process.wait.side_effect = [subprocess.TimeoutExpired(["python", "converter.py"], 15), 0]
        output = io.StringIO()
        with mock.patch.object(preparation.subprocess, "Popen", return_value=process) as launch, \
                contextlib.redirect_stdout(output):
            preparation.run_native_conversion(["venv python.exe", "converter.py"])
        self.assertIn("still running", output.getvalue())
        self.assertEqual(launch.call_args.args[0], ["venv python.exe", "converter.py"])
        self.assertNotIn("stdout", launch.call_args.kwargs)
        self.assertNotIn("stderr", launch.call_args.kwargs)
        self.assertEqual(launch.call_args.kwargs["env"]["PYTHONUNBUFFERED"], "1")
        process.terminate.assert_not_called()

    def test_native_interrupt_terminates_only_its_child_process(self):
        process = mock.Mock()
        process.wait.side_effect = [KeyboardInterrupt, 0]
        process.poll.return_value = None
        with mock.patch.object(preparation.subprocess, "Popen", return_value=process), \
                contextlib.redirect_stdout(io.StringIO()):
            with self.assertRaises(KeyboardInterrupt):
                preparation.run_native_conversion(["venv-python.exe", "converter.py"])
        process.terminate.assert_called_once_with()
        process.kill.assert_not_called()
        self.assertEqual(process.wait.call_args.kwargs["timeout"], 5)

    def test_native_failure_and_deadline_never_return_success(self):
        for timed_out in (False, True):
            process = mock.Mock()
            process.wait.return_value = 0 if timed_out else 23
            process.poll.return_value = None if timed_out else 23
            with self.subTest(timed_out=timed_out), \
                    mock.patch.object(preparation.subprocess, "Popen", return_value=process), \
                    mock.patch.object(preparation.time, "monotonic", side_effect=[0, 61 if timed_out else 0]), \
                    contextlib.redirect_stdout(io.StringIO()):
                with self.assertRaisesRegex(RuntimeError, "exceeded" if timed_out else "exit code 23"):
                    preparation._run_native_step(["venv-python.exe", "converter.py"], "Native conversion", 60)
            if timed_out:
                process.terminate.assert_called_once_with()
            else:
                process.terminate.assert_not_called()

    def test_native_main_bypasses_docker_and_validates_only_successful_conversion(self):
        with tempfile.TemporaryDirectory(prefix="native project ") as temporary:
            root = Path(temporary)
            calibration = collection(root / "private/calibration-done")
            model = root / "model.onnx"
            model.write_bytes(b"public model fixture")
            python = root / "isolated environment/Scripts/python.exe"
            for failed in (False, True):
                output = root / ("failed" if failed else "complete")
                with self.subTest(failed=failed), \
                        mock.patch.object(preparation, "PROJECT_ROOT", root), \
                        mock.patch.object(preparation, "check_docker") as docker, \
                        mock.patch.object(preparation, "prepare_native_environment", return_value=python), \
                        mock.patch.object(preparation, "ensure_model", return_value=model), \
                        mock.patch.object(preparation, "run_native_conversion", side_effect=RuntimeError("Native conversion failed") if failed else None) as convert, \
                        mock.patch.object(preparation, "validate_dlpu_candidate") as validate, \
                        mock.patch.object(preparation, "remove_completed_container") as remove, \
                        contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                    result = preparation.main(["--native", "--calibration-dir", str(calibration), "--output-dir", str(output)])
                self.assertEqual(result, 1 if failed else 0)
                docker.assert_not_called()
                remove.assert_not_called()
                command = convert.call_args.args[0]
                self.assertEqual(command[0], str(python))
                self.assertEqual(command[command.index("--model") + 1], str(model))
                self.assertEqual(command[command.index("--calibration-dir") + 1], str(calibration))
                self.assertNotIn("--synthetic-calibration-smoke-only", command)
                if failed:
                    validate.assert_not_called()
                else:
                    validate.assert_called_once_with(output)
                self.assertEqual(len(list(calibration.glob("scene_*.jpg"))), 100)

    def test_existing_output_stops_before_download_or_container_conversion(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            calibration = collection(root / "private/calibration-done")
            output = root / "private/dlpu-candidate/existing"
            output.mkdir(parents=True)
            sentinel = output / "yunet_candidate_int8.tflite"
            sentinel.write_bytes(b"previous candidate")
            with mock.patch.object(preparation, "PROJECT_ROOT", root), \
                    mock.patch.object(preparation, "check_docker", return_value="docker"), \
                    mock.patch.object(preparation, "ensure_model") as ensure, \
                    mock.patch.object(preparation.subprocess, "run") as run, \
                    contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                result = preparation.main(["--calibration-dir", str(calibration), "--output-dir", str(output)])
            self.assertNotEqual(result, 0)
            ensure.assert_not_called()
            run.assert_not_called()
            self.assertEqual(sentinel.read_bytes(), b"previous candidate")


if __name__ == "__main__":
    unittest.main()
