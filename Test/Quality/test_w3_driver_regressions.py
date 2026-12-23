"""Regression tests for the W3 driver, pipeline, build and platform fixes."""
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
        "src/Compiler/Driver/ProjectKrt.c": [
            "-DKrtSafeMalloc=test_malloc", "-DKrtSafeRealloc=test_realloc", "-DKrtSafeStrdup=test_strdup"],
        "src/Compiler/Middle/Ir/IrOptimizer.c": ["-DKrtSafeCalloc=test_calloc"],
    }
    units = [(HERE / "test_w3_driver_regressions.c", build / "harness.o", [])]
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
class W3DriverRegressions(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory(prefix="krt w3 driver ")
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)

    def run_compiler(self, *arguments, cwd, expected=0):
        result = subprocess.run([str(COMPILER), *map(str, arguments)], cwd=cwd,
                                capture_output=True, text=True, timeout=60)
        self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
        return result

    def test_c_driver_regressions(self):
        binary = compile_harness(self.root)
        if binary is None:
            self.skipTest("build ArkLink and provide a C compiler first")
        work = self.root / "work"
        work.mkdir()
        (work / "Main.krt").write_text("int32 main() { return 0; }\n")
        self.run_compiler("target", "kro", "Main.krt", "-o", "out.kro", "--keep-temp", cwd=work)
        valid_kro = work / "Main.kro"
        self.assertTrue(valid_kro.is_file())
        environment = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:halt_on_error=1", UBSAN_OPTIONS="halt_on_error=1")
        result = subprocess.run([str(binary), str(work), str(valid_kro)], env=environment,
                                capture_output=True, text=True, timeout=120)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("W3 driver regressions passed", result.stdout)

    def test_project_krt_short_circuit_cli(self):
        work = self.root / "short"
        work.mkdir()
        (work / "Main.krt").write_text("int32 main() { return 0; }\n")
        (work / "project.krt").write_text(
            "function Configure(Project p) {\n"
            '    p.Name("Short");\n'
            '    p.Type("console");\n'
            '    p.Sources("Main.krt");\n'
            "    p.CompileTogether(true);\n"
            '    p.Output("Program");\n'
            "    if (false && unknownFlag) {\n"
            '        p.Name("Never");\n'
            "    }\n"
            "    if (true || unknownFlag) {\n"
            '        p.Name("Always");\n'
            "    }\n"
            "}\n"
        )
        self.run_compiler("project.krt", "-o", "Program", cwd=work)
        self.assertTrue((work / "Program").is_file())

        (work / "project.krt").write_text(
            "function Configure(Project p) {\n"
            '    p.Name("Short");\n'
            '    p.Type("console");\n'
            '    p.Sources("Main.krt");\n'
            "    p.CompileTogether(true);\n"
            '    p.Output("Program");\n'
            "    if (true && unknownFlag) {\n"
            '        p.Name("Never");\n'
            "    }\n"
            "}\n"
        )
        result = self.run_compiler("project.krt", "-o", "Program", cwd=work, expected=1)
        self.assertIn("unknown variable 'unknownFlag' in condition", result.stderr)

    def test_create_template_preserves_existing_dir_without_stdlib(self):
        binary_dir = self.root / "bin"
        binary_dir.mkdir()
        compiler = binary_dir / "KrtC"
        shutil.copy2(COMPILER, compiler)
        work = self.root / "work"
        work.mkdir()
        existing = work / "existing"
        existing.mkdir()
        result = subprocess.run([str(compiler), "new", "console", "existing"], cwd=work,
                                capture_output=True, text=True, timeout=60)
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertTrue(existing.is_dir())
        self.assertEqual(list(existing.iterdir()), [])

    def test_runtime_object_list_is_shared(self):
        header = (SOURCE / "Compiler/Driver/ArkLinkIntegration.h").read_text()
        implementation = (SOURCE / "Compiler/Driver/ArkLinkIntegration.c").read_text()
        parallel = (SOURCE / "Compiler/Driver/ParallelCompilerLink.c").read_text()
        self.assertIn("/** @brief Return the shared NULL-terminated runtime object name table", header)
        self.assertIn("const char* const* KrtArkLinkRuntimeObjectNames(int* count);", header)
        self.assertIn("KrtArkLinkRuntimeObjectNames", parallel)
        self.assertNotIn("KrtString.o", parallel)
        self.assertNotIn("output_cache.o", parallel)
        for name in ("runtime.o", "krt_memory.o", "krt_string.o", "krt_printf.o", "krt_misc.o", "allocator.o"):
            self.assertIn('"' + name + '"', implementation)

    def test_stdlib_cache_requires_program_root(self):
        source = (SOURCE / "Compiler/Pipeline/StdlibCache.inc").read_text()
        self.assertIn("entry->ast->type != AST_PROGRAM", source)
        self.assertNotIn("entry->ast->type != AST_BLOCK", source)


if __name__ == "__main__":
    unittest.main()
