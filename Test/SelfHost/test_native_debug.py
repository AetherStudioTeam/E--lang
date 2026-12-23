"""Use readelf and GDB against the compiler's own DWARF emission."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
COMPILER = Path(os.environ.get("SELFHOST_COMPILER", ROOT / "build/selfhost/stage2/program")).resolve()
LINKER = Path(os.environ.get("ARKLINK", ROOT / "build/ArkLink/ArkLink")).resolve()
if "ARKLINK" not in os.environ and not LINKER.is_file():
    LINKER = ROOT / "ArkLink/build/ArkLink"
READELF = shutil.which("readelf")
GDB = shutil.which("gdb")


@unittest.skipUnless(COMPILER.is_file() and LINKER.is_file() and READELF and GDB,
                     "build the native compiler and ArkLink and install readelf and gdb first")
class NativeDebugTests(unittest.TestCase):
    def test_fixed_array_types_and_element_locations(self):
        with tempfile.TemporaryDirectory(prefix="kairote-dwarf-array-") as directory:
            work = Path(directory)
            source = work / "arrays.krt"
            source.write_text('''int32 inspect() {
    int64 values[3];
    values[0]=7;values[1]=19;values[2]=23;
    return (int32)values[1]+(int32)values[2];
}
int32 main(){return inspect()-42;}
''')
            output = work / "program"
            result = subprocess.run([str(COMPILER), str(source), "--debug", "-O2", "--linker", str(LINKER), "-o", str(output)],
                                    capture_output=True, text=True, timeout=45, cwd=ROOT)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            information = subprocess.run([READELF, "--debug-dump=info", output], capture_output=True, text=True, timeout=10)
            self.assertIn("DW_TAG_array_type", information.stdout)
            self.assertIn("DW_TAG_subrange_type", information.stdout)
            debugger = subprocess.run([GDB, "-q", "-batch", output, "-ex", "set disable-randomization off",
                                       "-ex", "break 4", "-ex", "run", "-ex", "print values[1]", "-ex", "print values[2]"],
                                      capture_output=True, text=True, timeout=15)
            self.assertEqual(debugger.returncode, 0, debugger.stdout + debugger.stderr)
            self.assertIn("= 19", debugger.stdout)
            self.assertIn("= 23", debugger.stdout)

    def test_source_lines_parameters_locals_and_struct_fields(self):
        with tempfile.TemporaryDirectory(prefix="kairote-dwarf-") as directory:
            work = Path(directory)
            source = work / "debug program.krt"
            source.write_text("""struct Pair { public int64 x; public int32 y; }
int32 inspect(int32 incoming) {
    int64 scalar = incoming + 30;
    Pair pair = new Pair();
    pair.x = scalar;
    pair.y = 9;
    return (int32)pair.x + pair.y;
}
int32 main() { return inspect(3) - 42; }
""")
            program = work / "program"
            compile_result = subprocess.run([str(COMPILER), str(source), "--debug", "-O2", "--linker", str(LINKER), "-o", str(program)],
                                            capture_output=True, text=True, timeout=45, cwd=ROOT)
            self.assertEqual(compile_result.returncode, 0, compile_result.stdout + compile_result.stderr)
            result = subprocess.run([str(program)], capture_output=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stderr)
            info = subprocess.run([READELF, "--debug-dump=info", str(program)], capture_output=True, text=True, timeout=10)
            self.assertEqual(info.returncode, 0, info.stderr)
            self.assertIn("DW_TAG_structure_type", info.stdout)
            self.assertIn("DW_TAG_formal_parameter", info.stdout)
            self.assertIn("DW_OP_fbreg", info.stdout)
            self.assertNotIn("Warning:", info.stderr)
            decoded = subprocess.run([READELF, "--debug-dump=decodedline", str(program)], capture_output=True, text=True, timeout=10)
            self.assertIn("debug program.krt", decoded.stdout)
            debugger = subprocess.run([GDB, "-q", "-batch", str(program), "-ex", "set disable-randomization off",
                                       "-ex", "break inspect", "-ex", "run", "-ex", "print incoming",
                                       "-ex", "break 7", "-ex", "continue", "-ex", "print scalar", "-ex", "print pair.x", "-ex", "print pair.y"],
                                      capture_output=True, text=True, timeout=15)
            self.assertEqual(debugger.returncode, 0, debugger.stdout + debugger.stderr)
            self.assertIn("= 3", debugger.stdout)
            self.assertGreaterEqual(debugger.stdout.count("= 33"), 2, debugger.stdout + debugger.stderr)
            self.assertIn("= 9", debugger.stdout)


if __name__ == "__main__":
    unittest.main()
