"""Regression tests for project.krt library resolution with explicit .kro names."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
COMPILER = Path(os.environ.get("KRTC", ROOT / "Re.KrtC/build/KrtC")).resolve()
if "KRTC" not in os.environ and not COMPILER.is_file():
    COMPILER = (ROOT / "build/Re.KrtC/KrtC").resolve()

LIBRARY = "namespace Demo { int64 Add(int64 a, int64 b) { return a + b; } }\n"
MAIN = "namespace Demo { extern int64 Add(int64 left, int64 right); }\nint32 main() { return (int32)Demo.Add(19, 23); }\n"


@unittest.skipUnless(COMPILER.is_file(), "build KrtC first")
class ProjectLibraryTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory(prefix="krt project library ")
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)

    def run_compiler(self, *arguments, cwd, expected=0):
        result = subprocess.run([str(COMPILER), *map(str, arguments)], cwd=cwd,
                                capture_output=True, text=True, timeout=60)
        self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
        return result

    def create_library(self, work, destination):
        scratch = work / "library-build"
        scratch.mkdir(parents=True, exist_ok=True)
        (scratch / "Math.krt").write_text(LIBRARY)
        (scratch / "Dummy.krt").write_text("int32 main() { return 0; }\n")
        self.run_compiler("--keep-temp", "Dummy.krt", "Math.krt", "output", "DummyOut", cwd=scratch)
        object_path = scratch / "Math.kro"
        self.assertEqual(object_path.read_bytes()[:4], b"KRO\0")
        destination.parent.mkdir(parents=True, exist_ok=True)
        destination.write_bytes(object_path.read_bytes())

    def configure(self, work, library, *, compile_together=True):
        (work / "Main.krt").write_text(MAIN)
        together = "true" if compile_together else "false"
        (work / "project.krt").write_text(
            "function Configure(Project p) {\n"
            '    p.Name("MathDemo");\n'
            '    p.Type("console");\n'
            f'    p.Sources("Main.krt");\n'
            f'    p.Libraries("{library}");\n'
            f"    p.CompileTogether({together});\n"
            '    p.Output("Program");\n'
            "}\n"
        )

    def assert_built(self, output):
        self.assertTrue(output.is_file(), f"missing {output}")
        if sys.platform.startswith("linux"):
            run = subprocess.run([str(output)], cwd=output.parent, capture_output=True, text=True, timeout=10)
            self.assertEqual(run.returncode, 42, run.stdout + run.stderr)

    def test_explicit_kro_extension_resolves_library(self):
        work = self.root / "explicit"
        self.create_library(work, work / "Math.kro")
        self.configure(work, "Math.kro")
        result = self.run_compiler("project.krt", cwd=work)
        self.assertIn("Linking library: Math.kro", result.stderr)
        self.assert_built(work / "bin/linux/Program")

    def test_libraries_subdirectories_resolve_explicit_kro_names(self):
        for index, relative in enumerate(("libs/Math.kro", "libs/System/Math.kro")):
            with self.subTest(relative=relative):
                work = self.root / f"search-{index}"
                self.create_library(work, work / relative)
                self.configure(work, "Math.kro")
                result = self.run_compiler("project.krt", cwd=work)
                self.assertIn("Linking library: Math.kro", result.stderr)
                self.assert_built(work / "bin/linux/Program")

    def test_extensionless_and_explicit_paths_still_resolve(self):
        cases = (
            ("Math", "Math.kro", "Linking library: Math ->"),
            ("libs/Math.kro", "libs/Math.kro", "Linking library: libs/Math.kro ->"),
        )
        for index, (library, relative, message) in enumerate(cases):
            with self.subTest(library=library):
                work = self.root / f"compat-{index}"
                self.create_library(work, work / relative)
                self.configure(work, library)
                result = self.run_compiler("project.krt", cwd=work)
                self.assertIn(message, result.stderr)
                self.assert_built(work / "bin/linux/Program")

    def test_independent_project_resolves_library_relative_to_project_file(self):
        work = self.root / "independent"
        self.create_library(work, work / "Math.kro")
        self.configure(work, "Math.kro", compile_together=False)
        result = self.run_compiler(work / "project.krt", cwd=self.root)
        self.assertIn("Linking library: Math.kro", result.stderr)
        self.assert_built(work / "bin/linux/Program")


if __name__ == "__main__":
    unittest.main()
