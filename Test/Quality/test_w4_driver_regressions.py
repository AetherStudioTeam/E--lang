"""Regression tests for the W4 driver, pipeline and platform fixes."""
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent
SOURCE = ROOT / "Re.KrtC/src"
COMPILER = Path(os.environ.get("KRTC", ROOT / "Re.KrtC/build/KrtC")).resolve()
if "KRTC" not in os.environ and not COMPILER.is_file():
    COMPILER = (ROOT / "build/Re.KrtC/KrtC").resolve()
CC = os.environ.get("CC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


def library_dir():
    for candidate in (ROOT / "build/ArkLink", ROOT / "ArkLink/build"):
        if (candidate / "libarklink.a").is_file():
            return candidate
    return None


def build_sources():
    text = (ROOT / "Re.KrtC/build.zig").read_text()
    return [name for name in re.findall(r'"(src/[^"]+\.c)"', text) if name != "src/Main.c"]


def compile_harness(directory):
    libdir = library_dir()
    if CC is None or libdir is None:
        return None
    includes = [SOURCE, SOURCE / "Core", SOURCE / "Tools", ROOT / "Re.KrtC/Shared",
                ROOT / "Re.KrtC/StubInclude", ROOT / "ArkLink/include"]
    flags = [CC, "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-fsanitize=address,undefined",
             "-fno-omit-frame-pointer", *["-I" + str(path) for path in includes]]
    build = directory / "build"
    build.mkdir()
    overrides = {
        "src/Compiler/Driver/ProjectKrt.c": ["-DKrtSafeStrdup=test_strdup"],
        "src/Compiler/Pipeline/CompilerPipeline.c": ["-DKrtSafeStrdup=test_strdup"],
    }
    units = [(HERE / "test_w4_driver_regressions.c", build / "harness.o", [])]
    for name in build_sources():
        units.append((ROOT / "Re.KrtC" / name, build / (Path(name).stem + ".o"), overrides.get(name, [])))

    def compile_unit(unit):
        source, output, extra = unit
        command = [*flags, *extra, "-c", str(source), "-o", str(output)]
        result = subprocess.run(command, capture_output=True, text=True, timeout=120)
        if result.returncode != 0:
            raise AssertionError(result.stdout + result.stderr)

    with ThreadPoolExecutor(max_workers=min(8, os.cpu_count() or 4)) as executor:
        list(executor.map(compile_unit, units))
    binary = directory / "bin/harness"
    binary.parent.mkdir()
    link = [CC, "-fsanitize=address,undefined", "-fno-omit-frame-pointer", *[str(unit[1]) for unit in units],
            "-L" + str(libdir), "-larklink", "-lm", "-lpthread"]
    if not os.uname().sysname == "Darwin":
        link.append("-ldl")
    link += ["-o", str(binary)]
    result = subprocess.run(link, capture_output=True, text=True, timeout=120)
    if result.returncode != 0:
        raise AssertionError(result.stdout + result.stderr)
    return binary


@unittest.skipUnless(COMPILER.is_file(), "build KrtC first")
class W4DriverRegressions(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory(prefix="krt w4 driver ")
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)

    def run_compiler(self, *arguments, cwd, expected=0):
        result = subprocess.run([str(COMPILER), *map(str, arguments)], cwd=cwd,
                                capture_output=True, text=True, timeout=60)
        self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
        return result

    def test_project_krt_parse_errors_are_rejected(self):
        work = self.root / "broken"
        work.mkdir()
        (work / "Main.krt").write_text("int32 main() { return 0; }\n")
        (work / "project.krt").write_text(
            "function Configure(Project p) {\n"
            '    p.Name("Broken"\n'
            '    p.Type("console");\n'
            '    p.Sources("Main.krt");\n'
            '    p.Output("Program");\n'
            "}\n"
        )
        result = self.run_compiler("project.krt", "-o", "Program", cwd=work, expected=1)
        self.assertIn("解析错误", result.stderr)

        (work / "project.krt").write_text(
            "function Configure(Project p) {\n"
            '    p.Name("Truncated");\n'
            '    p.Type("console");\n'
        )
        result = self.run_compiler("project.krt", "-o", "Program", cwd=work, expected=1)
        self.assertIn("解析错误", result.stderr)

    def test_project_link_uses_unified_diagnostics(self):
        work = self.root / "link"
        work.mkdir()
        (work / "Math.krt").write_text("namespace Demo { int64 Add(int64 a, int64 b) { return a + b; } }\n")
        (work / "Dummy.krt").write_text("int32 main() { return 0; }\n")
        self.run_compiler("--keep-temp", "Dummy.krt", "Math.krt", "output", "DummyOut", cwd=work)
        self.assertTrue((work / "Math.kro").is_file())
        (work / "Main.krt").write_text(
            "namespace Demo { extern int64 Add(int64 left, int64 right); }\n"
            "int32 main() { return (int32)Demo.Add(19, 23); }\n"
        )
        (work / "project.krt").write_text(
            "function Configure(Project p) {\n"
            '    p.Name("MathDemo");\n'
            '    p.Type("console");\n'
            '    p.Sources("Main.krt");\n'
            '    p.Libraries("Math.kro");\n'
            "    p.CompileTogether(true);\n"
            '    p.Output("Program");\n'
            "}\n"
        )
        result = self.run_compiler("project.krt", cwd=work)
        self.assertIn("[KRT_WARNING] Linking library: Math.kro ->", result.stderr)
        self.assertNotIn("[Project]", result.stderr)

    def test_c_driver_regressions(self):
        binary = compile_harness(self.root)
        if binary is None:
            self.skipTest("build ArkLink and provide a C compiler first")
        work = self.root / "work"
        work.mkdir()
        environment = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:halt_on_error=1", UBSAN_OPTIONS="halt_on_error=1")
        result = subprocess.run([str(binary), str(work)], cwd=work, env=environment,
                                capture_output=True, text=True, timeout=120)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("W4 driver regressions passed", result.stdout)


if __name__ == "__main__":
    unittest.main()
