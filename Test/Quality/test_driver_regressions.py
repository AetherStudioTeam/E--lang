"""Regression tests for driver source reading and project.krt library probing."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
COMPILER = Path(os.environ.get("KRTC", ROOT / "Re.KrtC/build/KrtC")).resolve()
if "KRTC" not in os.environ and not COMPILER.is_file():
    COMPILER = (ROOT / "build/Re.KrtC/KrtC").resolve()


@unittest.skipUnless(COMPILER.is_file(), "build KrtC first")
class DriverRegressionTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory(prefix="krt driver regressions ")
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)

    def run_compiler(self, *arguments, cwd, expected=0):
        result = subprocess.run([str(COMPILER), *map(str, arguments)], cwd=cwd,
                                capture_output=True, text=True, timeout=60)
        self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
        return result

    def write_project(self, work, configuration):
        (work / "Main.krt").write_text("int32 main() { return 0; }\n")
        (work / "project.krt").write_text(configuration)

    def test_crlf_source_reads_completely(self):
        work = self.root / "crlf"
        work.mkdir()
        (work / "main.krt").write_bytes(b"int32 main() {\r\n    return 7;\r\n}\r\n")
        self.run_compiler("main.krt", "-o", "program", cwd=work)
        self.assertTrue((work / "program").is_file())

    def test_project_library_probe_ignores_libs_libs_kro(self):
        work = self.root / "probe"
        (work / "libs").mkdir(parents=True)
        (work / "libs" / "libs.kro").write_bytes(b"not a KRO object")
        self.write_project(
            work,
            "function Configure(Project p) {\n"
            '    p.Name("Probe");\n'
            '    p.Type("console");\n'
            '    p.Sources("Main.krt");\n'
            '    p.Libraries("Math");\n'
            "    p.CompileTogether(true);\n"
            '    p.Output("Program");\n'
            "}\n",
        )
        result = self.run_compiler("project.krt", "-o", "Program", cwd=work, expected=1)
        self.assertIn("Project dependency not found: Math", result.stderr)

    def test_project_unknown_calls_are_ignored(self):
        work = self.root / "lenient"
        work.mkdir()
        self.write_project(
            work,
            "function Configure(Project p) {\n"
            '    p.Name("Lenient");\n'
            '    p.Source("Missing.krt");\n'
            '    p.Includes("missing");\n'
            '    p.Type("console");\n'
            '    p.Sources("Main.krt");\n'
            "    p.CompileTogether(true);\n"
            '    p.Output("Program");\n'
            "}\n",
        )
        self.run_compiler("project.krt", "-o", "Program", cwd=work)
        self.assertTrue((work / "Program").is_file())


if __name__ == "__main__":
    unittest.main()
