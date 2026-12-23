"""Regression tests for Re.KrtC IrGen lowering of fixed declarations."""
import os
from pathlib import Path
import resource
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
COMPILER = Path(os.environ.get("KRTC", ROOT / "Re.KrtC/build/KrtC")).resolve()


def no_core():
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))


class FixedStatementRegressions(unittest.TestCase):
    def check_program(self, source, expected_exit=0):
        if not COMPILER.is_file():
            self.skipTest(f"KrtC compiler not found at {COMPILER}")
        with tempfile.TemporaryDirectory(prefix="kairote-fixed-") as directory:
            work = Path(directory)
            libs = ROOT / "libs"
            if libs.is_dir():
                (work / "libs").symlink_to(libs)
            source_path = work / "Main.krt"
            binary = work / "Main"
            source_path.write_text(source)
            result = subprocess.run([str(COMPILER), str(source_path), "output", str(binary)], cwd=work,
                                    capture_output=True, text=True, timeout=60)
            output = result.stdout + result.stderr
            self.assertNotIn("[KrtMemoryError]", output, output + source)
            self.assertNotIn("AddressSanitizer", output, output + source)
            self.assertNotIn("runtime error:", output, output + source)
            self.assertEqual(result.returncode, 0, output + source)
            try:
                executed = subprocess.run([str(binary)], capture_output=True, text=True, timeout=10,
                                          preexec_fn=no_core)
            except OSError as exc:
                self.skipTest(f"compiled binary cannot execute on this host: {exc}")
            self.assertEqual(executed.returncode, expected_exit,
                             f"exit={executed.returncode}\n{source}\n{executed.stderr}")

    def test_fixed_byte_array_pointer(self):
        self.check_program(
            "int32 main(){unsafe(using krt.mem;){byte[] b=new byte[1];fixed(byte* p=b){p[0]=7;}return b[0];}}",
            expected_exit=7)

    def test_fixed_struct_pointer(self):
        self.check_program("""
struct Pair { public int32 a; public int32 b; }
int32 main() {
    Pair[] items = [new Pair()];
    items[0].a = 5;
    items[0].b = 6;
    unsafe(using krt.mem;) {
        fixed(Pair* p = items) {
            p[0].a = 9;
            p[0].b = 11;
        }
    }
    return items[0].a == 9 && items[0].b == 11 ? 0 : 1;
}
""")

    def test_fixed_pointer_variable(self):
        self.check_program("""
int32 main() {
    byte[] b = new byte[1];
    b[0] = 7;
    unsafe(using krt.mem;) {
        byte* raw = (byte*)b;
        fixed(byte* p = raw) {
            p[0] = 9;
        }
    }
    return b[0] == 9 ? 0 : 1;
}
""")

    def test_fixed_string_pointer(self):
        self.check_program(
            "int32 main(){unsafe(using krt.mem;){fixed(char* text=\"site\"){"
            "if(text[0]!='s'||text[3]!='e'){return 2;}}return 0;}}")

    def test_fixed_shadows_outer_variable_and_restores_scope(self):
        self.check_program("""
int32 main() {
    unsafe(using krt.mem;) {
        byte[] b = new byte[1];
        byte* p = (byte*)0;
        fixed(byte* p = b) {
            p[0] = 7;
        }
        if (p != (byte*)0 || b[0] != 7) { return 1; }
        fixed(byte* p = b) {
            p[0] = 9;
        }
        return b[0] == 9 ? 0 : 2;
    }
}
""")

    def test_fixed_plain_and_nested_declarations(self):
        self.check_program("""
int32 main() {
    unsafe(using krt.mem;) {
        byte[] b = new byte[2];
        fixed(b) {
            fixed(byte* first = b) {
                fixed(byte* second = b) {
                    first[0] = 3;
                    second[1] = 4;
                }
            }
        }
        return b[0] == 3 && b[1] == 4 ? 0 : 1;
    }
}
""")


if __name__ == "__main__":
    unittest.main()
