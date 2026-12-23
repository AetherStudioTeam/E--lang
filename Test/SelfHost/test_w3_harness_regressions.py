"""Regression tests for SelfHost harness error handling and evidence tracking."""
from contextlib import redirect_stderr
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest

from Test.SelfHost import Bootstrap
from Test.SelfHost import RunStandardLibrary
from Test.SelfHost import test_http_server
from Test.SelfHost import test_windows_host


ROOT = Path(__file__).resolve().parents[2]


class StopProcessTests(unittest.TestCase):
    def test_stop_process_kills_process_that_ignores_sigterm(self):
        process = subprocess.Popen(
            [sys.executable, "-c",
             "import signal, time; signal.signal(signal.SIGTERM, signal.SIG_IGN); "
             "print('ready', flush=True); time.sleep(60)"],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.addCleanup(lambda: process.poll() is None and process.kill())
        self.assertEqual(process.stdout.readline(), b"ready\n")
        started = time.monotonic()
        stdout, stderr = test_http_server.stop_process(process)
        self.assertLess(time.monotonic() - started, 10)
        self.assertIsNotNone(process.poll())
        self.assertEqual(stdout, b"")
        self.assertEqual(stderr, b"")

    def test_stop_process_reaps_exited_process(self):
        process = subprocess.Popen([sys.executable, "-c", "print('done')"],
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.addCleanup(lambda: process.poll() is None and process.kill())
        self.assertEqual(process.wait(timeout=5), 0)
        stdout, stderr = test_http_server.stop_process(process)
        self.assertEqual(stdout, b"done\n")
        self.assertEqual(stderr, b"")
        self.assertEqual(process.returncode, 0)


class RecordedResultTests(unittest.TestCase):
    def test_expected_failure_and_unexpected_success_update_status(self):
        class Cases(unittest.TestCase):
            @unittest.expectedFailure
            def test_expected_failure(self):
                self.fail("expected")

            @unittest.expectedFailure
            def test_unexpected_success(self):
                pass

        for name, status in (("test_expected_failure", "expected_failure"),
                             ("test_unexpected_success", "unexpected_success")):
            with self.subTest(name=name):
                result = RunStandardLibrary.RecordedResult(io.StringIO(), True, 0)
                case = Cases(name)
                case(result)
                self.assertEqual(result.records[case.id()]["status"], status)


class BootstrapEvidenceTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory(prefix="krt-bootstrap-evidence-")
        self.addCleanup(self.directory.cleanup)
        self.work = Path(self.directory.name) / "work"
        self.seed = Path(self.directory.name) / "KrtC"
        self.linker = Path(self.directory.name) / "ArkLink"
        self.seed.write_bytes(b"seed")
        self.linker.write_bytes(b"linker")
        self.original = (Bootstrap.KRTC, Bootstrap.ARKLINK)
        self.addCleanup(self.restore)
        Bootstrap.KRTC, Bootstrap.ARKLINK = self.seed, self.linker

    def restore(self):
        Bootstrap.KRTC, Bootstrap.ARKLINK = self.original

    def test_evidence_snapshot_covers_acceptance_inputs_with_posix_keys(self):
        build = Bootstrap.Bootstrap(self.work)
        for path in build.artifact_paths():
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"artifact")
        snapshot = build.evidence_snapshot()
        inputs = snapshot["acceptance_input_sha256"]
        for path in ("SelfHost/RunNativeCompiler", "SelfHost/Runtime/Embed.py",
                     "Test/SelfHost/minios/bootstrap-init.c", "Test/SelfHost/Bootstrap.py"):
            self.assertIn(path, inputs)
        self.assertTrue(all("\\" not in path for path in inputs))
        self.assertEqual(snapshot["seed_sha256"], Bootstrap.file_sha256(self.seed))
        self.assertEqual(snapshot["linker_sha256"], Bootstrap.file_sha256(self.linker))
        dependencies = build.native_test_dependencies(["Test.SelfHost.test_native_linking"])
        self.assertIn("Test/SelfHost/test_native_linking.py", dependencies)
        self.assertTrue(all("\\" not in path for path in dependencies))

    def test_missing_seed_or_linker_raises_runtime_error(self):
        for attribute in ("KRTC", "ARKLINK"):
            with self.subTest(attribute=attribute):
                setattr(Bootstrap, attribute, Path(self.directory.name) / "missing")
                build = Bootstrap.Bootstrap(self.work)
                with self.assertRaisesRegex(RuntimeError, "Cannot verify artifact"):
                    if attribute == "KRTC":
                        build.seed()
                    else:
                        build.compile(self.seed, "int32 main(){return 0;}", "missing-linker")
                setattr(Bootstrap, attribute, self.seed if attribute == "KRTC" else self.linker)

    def test_main_reports_missing_seed_and_catches_oserror(self):
        Bootstrap.KRTC = Path(self.directory.name) / "missing"
        argv = sys.argv
        sys.argv = ["Bootstrap.py", "--work", str(self.work)]
        try:
            with redirect_stderr(io.StringIO()):
                self.assertEqual(Bootstrap.main(), 1)
        finally:
            sys.argv = argv
        original = Bootstrap.Bootstrap

        def fail(work):
            raise OSError("disk full")

        Bootstrap.Bootstrap = fail
        sys.argv = ["Bootstrap.py", "--work", str(self.work)]
        try:
            with redirect_stderr(io.StringIO()):
                self.assertEqual(Bootstrap.main(), 1)
        finally:
            sys.argv = argv
            Bootstrap.Bootstrap = original


class WindowsHostEncodingTests(unittest.TestCase):
    def test_record_writes_utf8_commands_jsonl(self):
        with tempfile.TemporaryDirectory(prefix="krt-windows-record-") as directory:
            case = test_windows_host.WindowsHostTests("test_compile_struct_class_closure_and_cross_linux")
            case.work = Path(directory)
            case.record({"argv": ["wine", "程序.exe"], "stdout": "中文😀"}, time.monotonic())
            text = (Path(directory) / "commands.jsonl").read_text(encoding="utf-8")
            self.assertIn("程序.exe", text)
            self.assertIn("中文😀", text)


class RunWineTimeoutTests(unittest.TestCase):
    def test_timeout_returns_124_and_cleanup_does_not_mask_it(self):
        with tempfile.TemporaryDirectory(prefix="krt-wine-timeout-") as directory:
            root = Path(directory)
            fake = root / "bin"
            fake.mkdir()
            for name, body in (("xvfb-run", "#!/bin/sh\nexec sleep 30\n"),
                               ("xauth", "#!/bin/sh\nexit 0\n"),
                               ("wineserver", "#!/bin/sh\nexit 0\n"),
                               ("timeout", "#!/bin/sh\nexit 0\n"),
                               ("wine", "#!/bin/sh\nexit 0\n")):
                path = fake / name
                path.write_text(body)
                path.chmod(0o755)
            env = dict(os.environ, PATH=f"{fake}{os.pathsep}{os.environ.get('PATH', '')}")
            result = subprocess.run(
                [sys.executable, str(ROOT / "Test/SelfHost/RunWine.py"),
                 "--work", str(root / "work"), "--timeout", "1"],
                env=env, capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 124, result.stdout + result.stderr)
            self.assertIn("timed out after 1s", result.stderr)


class MiniOSHarnessTimeoutTests(unittest.TestCase):
    def test_acceptance_command_timeout_records_failure(self):
        with tempfile.TemporaryDirectory(prefix="krt-minios-timeout-") as directory:
            root = Path(directory)
            fake = root / "bin"
            fake.mkdir()
            gcc = fake / "gcc"
            gcc.write_text("#!/bin/sh\nexec sleep 30\n")
            gcc.chmod(0o755)
            for name in ("kernel", "mkinitrd", "krtc", "arklink"):
                (root / name).write_bytes(b"input")
            sdk = root / "sdk-build"
            (sdk / "sdk").mkdir(parents=True)
            (sdk / "sdk/crt0.o").write_bytes(b"crt0")
            (sdk / "sdk/libminios.a").write_bytes(b"lib")
            work = root / "work"
            env = dict(os.environ, PATH=f"{fake}{os.pathsep}{os.environ.get('PATH', '')}")
            result = subprocess.run(
                [sys.executable, str(ROOT / "Test/SelfHost/RunMiniosAcceptance.py"),
                 "--mode", "smoke", "--kernel", str(root / "kernel"), "--mkinitrd", str(root / "mkinitrd"),
                 "--krtc", str(root / "krtc"), "--arklink", str(root / "arklink"),
                 "--minios", str(root / "minios"), "--sdk-build", str(sdk), "--work", str(work),
                 "--command-timeout", "1"],
                env=env, capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
            report = json.loads((work / "result.json").read_text(encoding="utf-8"))
            self.assertEqual(report["status"], "failed")
            self.assertIn("timed out", report["error"])
            self.assertIsNone(report["commands"][0]["returncode"])
            self.assertEqual(report["commands"][0]["timeout"], 1)

    def test_build_target_command_timeout_records_failure(self):
        with tempfile.TemporaryDirectory(prefix="krt-minios-build-") as directory:
            root = Path(directory)
            source_root = root / "source"
            (source_root / "SelfHost").mkdir(parents=True)
            (source_root / "SelfHost/Compiler.krt").write_text("int32 main(){return 0;}\n")
            for name in ("Bootstrap/Stage0Linux.krt.inc", "Runtime/PlatformLinux.krt.inc",
                         "Bootstrap/HostLinux.krt.inc"):
                path = source_root / "SelfHost" / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text("")
            seed = root / "seed"
            seed.write_text("#!/bin/sh\nexec sleep 30\n")
            seed.chmod(0o755)
            linker = root / "linker"
            linker.write_bytes(b"linker")
            work = root / "work"
            result = subprocess.run(
                [sys.executable, str(ROOT / "Test/SelfHost/build_minios_target.py"),
                 "--seed", str(seed), "--linker", str(linker), "--work", str(work),
                 "--source-root", str(source_root), "--command-timeout", "1"],
                capture_output=True, text=True, timeout=30)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("Timed out", result.stderr)
            report = json.loads((work / "build-report.json").read_text(encoding="utf-8"))
            self.assertEqual(report["status"], "failed")
            self.assertIsNone(report["commands"][0]["returncode"])
            self.assertEqual(report["commands"][0]["timeout"], 1)


if __name__ == "__main__":
    unittest.main()
