"""Regression checks for test tooling scripts and helpers."""
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))


def load_module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


class ToolingRegressions(unittest.TestCase):
    def test_fib_comparison_requires_affinity_support_for_cpu(self):
        code = (
            "import os, sys\n"
            "for name in ('sched_getaffinity', 'sched_setaffinity'):\n"
            "    if hasattr(os, name): delattr(os, name)\n"
            "sys.argv = ['FibComparison.py', '--cpu', '0']\n"
            "import FibComparison\n"
            "FibComparison.main()\n"
        )
        result = subprocess.run([sys.executable, "-c", code], cwd=ROOT / "Test/Performance",
                                capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 2)
        self.assertIn("--cpu requires Linux CPU affinity support", result.stderr)

    @unittest.skipUnless(hasattr(os, "sched_getaffinity"), "Linux CPU affinity only")
    def test_fib_comparison_rejects_unavailable_cpu(self):
        result = subprocess.run([sys.executable, str(ROOT / "Test/Performance/FibComparison.py"),
                                 "--cpu", "999999"], capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 2)
        self.assertIn("not in the available CPU set", result.stderr)

    def test_compare_daily_timeout_kills_process_group(self):
        module = load_module("CompareDaily", ROOT / "Test/SelfHost/CompareDaily.py")
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            selfhost, rekrtc = work / "selfhost", work / "rekrtc"
            selfhost.write_text("#!/bin/sh\n")
            rekrtc.write_text("#!/bin/sh\n")
            args = type("Args", (), {"work": work / "run", "selfhost": selfhost, "rekrtc": rekrtc})()
            comparison = module.Comparison(args)
            index, record = comparison.command(
                [sys.executable, "-c", "import time; time.sleep(30)"], work, 0.2)
            self.assertEqual(index, 0)
            self.assertTrue(record["timeout"])
            self.assertIsNone(record["returncode"])

    def test_compare_daily_timeout_does_not_hang_on_escaped_descendant(self):
        module = load_module("CompareDaily", ROOT / "Test/SelfHost/CompareDaily.py")
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            selfhost, rekrtc = work / "selfhost", work / "rekrtc"
            selfhost.write_text("#!/bin/sh\n")
            rekrtc.write_text("#!/bin/sh\n")
            args = type("Args", (), {"work": work / "run", "selfhost": selfhost, "rekrtc": rekrtc})()
            comparison = module.Comparison(args)
            code = ("import subprocess, sys, time\n"
                    "subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(4)'], start_new_session=True)\n"
                    "time.sleep(30)\n")
            _, record = comparison.command([sys.executable, "-c", code], work, 0.2)
            self.assertTrue(record["timeout"])
            self.assertIsNone(record["returncode"])

    def test_run_standard_library_rejects_empty_discovery(self):
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            compiler = work / "KrtC"
            compiler.write_text("#!/bin/sh\n")
            result = subprocess.run([sys.executable, str(ROOT / "Test/SelfHost/RunStandardLibrary.py"),
                                     "--compiler", str(compiler), "--work", str(work / "out"),
                                     "--pattern", "no_such_tests_*.py"],
                                    capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 2)
            self.assertIn("no tests discovered", result.stderr)

    def test_minios_bootstrap_source_uses_guest_path(self):
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            inputs = {}
            for name in ("kernel", "mkinitrd", "krtc", "arklink"):
                path = work / name
                path.write_text(name)
                inputs[name] = path
            sdk = work / "sdk-build"
            (sdk / "sdk").mkdir(parents=True)
            (sdk / "sdk/crt0.o").write_text("crt0")
            (sdk / "sdk/libminios.a").write_text("lib")
            minios = work / "minios"
            minios.mkdir()
            source = work / "Input.krt"
            source.write_text("int32 main(){return 0;}")
            stage2 = work / "stage2.kro"
            stage2.write_text("kro")
            for index, extra in enumerate(([], ["--guest-source-root", "/home/krt"])):
                run = work / f"run{index}"
                subprocess.run([
                    sys.executable, str(ROOT / "Test/SelfHost/run_minios_acceptance.py"),
                    "--mode", "bootstrap", "--kernel", str(inputs["kernel"]),
                    "--mkinitrd", str(inputs["mkinitrd"]), "--krtc", str(inputs["krtc"]),
                    "--arklink", str(inputs["arklink"]), "--minios", str(minios),
                    "--sdk-build", str(sdk), "--work", str(run),
                    "--source", str(source), "--stage2-kro", str(stage2), *extra],
                    capture_output=True, text=True, timeout=60)
                report = json.loads((run / "result.json").read_text())
                self.assertEqual(report["guest_sources"], ["/home/krt/Compiler-verified-input.krt"])
                self.assertNotIn(str(source), report["guest_sources"])

    def test_bootstrap_unittest_summary_accepts_singular_and_skipped(self):
        module = load_module("Bootstrap", ROOT / "Test/SelfHost/Bootstrap.py")
        singular = module.unittest_summary("s\n---\nRan 1 test in 0.000s\n\nOK (skipped=1)\n")
        self.assertEqual(singular, {"test_count": 1, "ok": True, "skipped": 1, "expected_failures": 0})
        plural = module.unittest_summary("Ran 12 tests in 0.5s\n\nOK (skipped=2, expected failures=1)\n")
        self.assertEqual(plural, {"test_count": 12, "ok": True, "skipped": 2, "expected_failures": 1})
        failed = module.unittest_summary("Ran 2 tests in 0.1s\n\nFAILED (failures=1)\n")
        self.assertFalse(failed["ok"])
        self.assertEqual(failed["test_count"], 2)

    def test_driver_resolves_relative_compiler_path(self):
        environment = dict(os.environ, SELFHOST_COMPILER="build/selfhost/stage2/program")
        result = subprocess.run([sys.executable, "-c",
                                 "from Test.SelfHost.test_driver import COMPILER; print(COMPILER)"],
                                cwd=ROOT, env=environment, capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout.strip(), str((ROOT / "build/selfhost/stage2/program").resolve()))

    def test_struct_linkage_digest_matches_hashlib(self):
        module = load_module("test_struct_linkage", ROOT / "Test/SelfHost/test_struct_linkage.py")
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "Data.bin"
            path.write_bytes(b"kairote" * 1000)
            self.assertEqual(module.StructLinkageTests.digest(path), hashlib.sha256(path.read_bytes()).hexdigest())

    def test_validate_writes_metadata_header_and_handles_timeout(self):
        for name, relative in (("O3Validate", "Test/Performance/O3Optimization/Validate.py"),
                               ("LLVMValidate", "Test/Performance/LLVMOptimization/Validate.py")):
            module = load_module(name, ROOT / relative)
            with tempfile.TemporaryDirectory() as directory:
                work = Path(directory)
                compiler = work / "KrtC"
                compiler.write_bytes(b"compiler-bytes")
                source = work / "RESULTS.md"
                source.write_text("| case | result |\n")
                destination = work / "NativeO2Syntax.md"
                module.write_report(source, destination, "Native", 2, compiler, False)
                text = destination.read_text()
                self.assertIn("研究: ", text)
                self.assertIn("配置: Native O2", text)
                self.assertIn("优化级别: -O2", text)
                self.assertIn("Sanitizer: 否", text)
                self.assertIn("生成时间 (UTC):", text)
                self.assertIn(hashlib.sha256(b"compiler-bytes").hexdigest(), text)
                self.assertIn("\n\n| case | result |\n", text)
                log = work / "timeout.log"
                returncode, failure = module.run_logged(
                    [sys.executable, "-c", "import time; time.sleep(5)"], work, dict(os.environ), log, timeout=0.2)
                self.assertIsNone(returncode)
                self.assertIn("timeout", failure)
                self.assertIn("TIMEOUT", log.read_text())
                returncode, failure = module.run_logged(
                    [sys.executable, "-c", "import sys; sys.exit(3)"], work, dict(os.environ), log, timeout=5)
                self.assertEqual(returncode, 3)
                self.assertIsNone(failure)

    def test_audit_detects_compiler_family_from_version_output(self):
        module = load_module("Audit", ROOT / "Test/Quality/Audit.py")
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            gcc = work / "fake-gcc"
            gcc.write_text("#!/bin/sh\necho 'gcc (GCC) 14.2.0'\n")
            gcc.chmod(0o755)
            clang = work / "fake-clang"
            clang.write_text("#!/bin/sh\necho 'clang version 19.1.7'\n")
            clang.chmod(0o755)
            self.assertEqual(module.compiler_info(str(gcc))[0], "gcc")
            self.assertEqual(module.compiler_info(str(clang))[0], "clang")


if __name__ == "__main__":
    unittest.main()
