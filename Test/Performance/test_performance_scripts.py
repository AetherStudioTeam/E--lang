"""Regression checks for performance benchmark scripts and native drivers."""
import importlib.util
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SCRIPTS = [
    "Test/Performance/LLVMOptimization/BudgetSelection/Measure.py",
    "Test/Performance/CodegenComparison/Run.py",
    "Test/Performance/CodegenOptimization/Run.py",
    "Test/Performance/CompileSpeed/Run.py",
    "Test/Performance/LLVMOptimization/CompileSpeed/Run.py",
    "Test/Performance/GeneralOptimization/Run.py",
    "Test/Performance/LLVMOptimization/Run.py",
    "Test/Performance/O3Optimization/Run.py",
    "Test/Performance/NativeFibBenchmarks.py",
]


def run_script(script, *arguments, system=None, drop_affinity=False):
    lines = ["import os, platform, runpy, sys"]
    if drop_affinity:
        lines += [
            "for name in ('sched_getaffinity', 'sched_setaffinity'):",
            "    if hasattr(os, name): delattr(os, name)",
        ]
    if system is not None:
        lines.append(f"platform.system = lambda: {system!r}")
    lines += [
        f"sys.argv = [{str(ROOT / script)!r}, *{list(arguments)!r}]",
        f"runpy.run_path({str(ROOT / script)!r}, run_name='__main__')",
    ]
    return subprocess.run([sys.executable, "-c", "\n".join(lines)],
                          capture_output=True, text=True, timeout=30)


class PerformanceScriptValidation(unittest.TestCase):
    def test_help_does_not_require_cpu_affinity(self):
        for script in SCRIPTS:
            with self.subTest(script=script):
                result = run_script(script, "--help", drop_affinity=True)
                self.assertEqual(result.returncode, 0, result.stderr)

    def test_non_linux_reports_platform_error(self):
        for script in SCRIPTS:
            with self.subTest(script=script):
                result = run_script(script, system="Darwin", drop_affinity=True)
                self.assertEqual(result.returncode, 2, result.stderr)
                self.assertIn("requires Linux", result.stderr)

    @unittest.skipUnless(platform.system() == "Linux" and hasattr(os, "sched_getaffinity"),
                         "Linux CPU affinity only")
    def test_unavailable_cpu_is_rejected(self):
        for script in SCRIPTS:
            with self.subTest(script=script):
                result = run_script(script, "--cpu", "999999")
                self.assertEqual(result.returncode, 2, result.stderr)
                self.assertIn("CPU", result.stderr)


class NativeFibDriver(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.directory = tempfile.TemporaryDirectory(prefix="kairote-nativefib-driver-")
        work = Path(cls.directory.name)
        stub = work / "stub.c"
        stub.write_text(
            "#include <stdint.h>\n"
            "int32_t fib_c(int32_t n) { return n; }\n"
            "int32_t fib_c_o2(int32_t n) { return n; }\n"
            "int32_t fib_asm(int32_t n) { return n; }\n")
        cls.binary = work / "driver"
        result = subprocess.run(
            [os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
             str(ROOT / "Test/Performance/NativeFib/Driver.c"), str(stub), "-o", str(cls.binary)],
            capture_output=True, text=True, timeout=60)
        if result.returncode:
            raise RuntimeError(result.stdout + result.stderr)

    @classmethod
    def tearDownClass(cls):
        cls.directory.cleanup()

    def test_empty_n_argument_is_rejected(self):
        result = subprocess.run([str(self.binary), "asm", ""], capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 2, result.stdout + result.stderr)

    def test_valid_n_argument_runs(self):
        result = subprocess.run([str(self.binary), "asm", "5"], capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(json.loads(result.stdout)["result"], 5)


def make_compile_speed_tree(root, script_relative):
    target = root / script_relative
    target.parent.mkdir(parents=True)
    shutil.copy2(ROOT / script_relative, target)
    shutil.copytree(ROOT / "libs", root / "libs")
    for relative in ("Test/SyntaxAudit/T00_Hello.krt", "Test/Pointers/test_unsafe_pointers.krt"):
        destination = root / relative
        destination.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(ROOT / relative, destination)
    return target


@unittest.skipUnless(platform.system() == "Linux" and hasattr(os, "sched_getaffinity"),
                     "CompileSpeed scripts require Linux CPU affinity")
class CompileSpeedStaleOutput(unittest.TestCase):
    def check_script(self, script_relative):
        with tempfile.TemporaryDirectory(prefix="kairote-compile-speed-") as directory:
            root = Path(directory)
            script = make_compile_speed_tree(root, script_relative)
            work = script.parent / "Work"
            for version in ("Before", "After"):
                folder = work / version
                folder.mkdir(parents=True)
                (folder / "Empty.elf").write_text("stale output")
            compiler = root / "fake-compiler"
            compiler.write_text("#!/bin/sh\nexit 0\n")
            compiler.chmod(0o755)
            output = root / "Results.json"
            result = subprocess.run(
                [sys.executable, str(script), "--before", str(compiler), "--after", str(compiler),
                 "--rounds", "1", "--output", str(output)],
                capture_output=True, text=True, timeout=120)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            report = json.loads(output.read_text())
            failures = report["cases"]["Empty"]["failures"]
            self.assertEqual(set(failures), {"Before", "After"})
            for failure in failures.values():
                self.assertEqual(failure["exit_code"], 0)
                self.assertIn("did not create output", failure["error"])
            self.assertFalse((work / "Before" / "Empty.elf").exists())
            self.assertFalse((work / "After" / "Empty.elf").exists())

    def test_compile_speed_rejects_stale_output(self):
        self.check_script("Test/Performance/CompileSpeed/Run.py")

    def test_llvm_compile_speed_rejects_stale_output(self):
        self.check_script("Test/Performance/LLVMOptimization/CompileSpeed/Run.py")


def load_module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


class LLVMValidateFailureReporting(unittest.TestCase):
    def test_run_logged_reports_timeout(self):
        module = load_module("LLVMValidate", ROOT / "Test/Performance/LLVMOptimization/Validate.py")
        with tempfile.TemporaryDirectory() as directory:
            log_path = Path(directory) / "timeout.log"
            returncode, failure = module.run_logged(
                [sys.executable, "-c", "import time; time.sleep(5)"], ROOT, dict(os.environ), log_path, timeout=0.2)
            self.assertIsNone(returncode)
            self.assertEqual(failure, "timeout after 0.2s")
            self.assertIn("TIMEOUT after 0.2s", log_path.read_text())

    def test_missing_results_report_is_recorded(self):
        module = load_module("LLVMValidate", ROOT / "Test/Performance/LLVMOptimization/Validate.py")
        with tempfile.TemporaryDirectory(prefix="kairote-validate-") as directory:
            work = Path(directory)
            compiler = work / "KrtC"
            compiler.write_text("#!/bin/sh\nexit 0\n")
            output = work / "out"
            calls = []

            def fake_run_logged(command, cwd, environment, log_path, timeout=300):
                calls.append(command)
                if "run.sh" in command[-1]:
                    return 0, None
                return 1, None

            original = module.run_logged
            original_argv = sys.argv
            module.run_logged = fake_run_logged
            sys.argv = ["Validate.py", "--compiler", str(compiler), "--output-dir", str(output)]
            try:
                with self.assertRaises(SystemExit) as context:
                    module.main()
            finally:
                module.run_logged = original
                sys.argv = original_argv
            self.assertEqual(context.exception.code, 1)
            report = json.loads((output / "Native.json").read_text())
            self.assertFalse(report["passed"])
            self.assertEqual(len(report["results"]), 10)
            self.assertEqual(len(calls), 10)
            syntax_rows = [row for row in report["results"] if row["name"].endswith("Syntax")]
            self.assertEqual(len(syntax_rows), 2)
            for row in syntax_rows:
                self.assertEqual(row["returncode"], 0)
                self.assertEqual(row["failure"], "missing RESULTS.md")


if __name__ == "__main__":
    unittest.main()
