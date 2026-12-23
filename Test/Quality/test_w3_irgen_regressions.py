"""Runtime regressions for the W3 IrGen fixes (KAIR-101)."""
import os
from pathlib import Path
import re
import resource
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
COMPILER = Path(os.environ.get("KRTC", ROOT / "Re.KrtC/build/KrtC")).resolve()


def no_core():
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))


class W3IrgenRegressions(unittest.TestCase):
    def compile_ir(self, source):
        with tempfile.TemporaryDirectory(prefix="kairote-w3-irgen-ir-") as directory:
            work = Path(directory)
            libs = work / "libs"
            if not libs.exists() and (ROOT / "libs").is_dir():
                libs.symlink_to(ROOT / "libs")
            src, ir = work / "Main.krt", work / "Main.ir"
            src.write_text(source)
            result = subprocess.run([str(COMPILER), str(src), "target", "ir", "output", str(ir)],
                                    cwd=work, capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr + source)
            return ir.read_text()

    def check(self, source, expected_exit=0, expected_stdout=None, error=None, flags=()):
        with tempfile.TemporaryDirectory(prefix="kairote-w3-irgen-") as directory:
            work = Path(directory)
            libs = work / "libs"
            if not libs.exists() and (ROOT / "libs").is_dir():
                libs.symlink_to(ROOT / "libs")
            src, binary = work / "Main.krt", work / "Main"
            src.write_text(source)
            result = subprocess.run([str(COMPILER), *flags, str(src), "output", str(binary)],
                                    cwd=work, capture_output=True, text=True, timeout=30)
            output = result.stdout + result.stderr
            self.assertNotIn("AddressSanitizer", output, output)
            self.assertNotIn("[KrtMemoryError]", output, output)
            if error:
                self.assertNotEqual(result.returncode, 0, output + source)
                self.assertIn(error, output, output + source)
                self.assertFalse(binary.exists(), output)
                return
            self.assertEqual(result.returncode, 0, output + source)
            executed = subprocess.run([str(binary)], capture_output=True, text=True, timeout=5,
                                      preexec_fn=no_core)
            self.assertEqual(executed.returncode, expected_exit,
                             f"exit={executed.returncode}\n{source}\n{executed.stderr}")
            if expected_stdout is not None:
                self.assertIn(expected_stdout, executed.stdout)

    def test_array_view_cast_targets_pointer_width(self):
        source = """
            int32 main() {
                int32[] a = [1, 2];
                unsafe(using krt.mem;) {
                    int32* p = (int32*)a;
                    int32[] b = (int32[])p;
                    if (b[0] != 1 || b[1] != 2) { return 1; }
                }
                return 0;
            }
        """
        ir = self.compile_ir(source)
        match = re.search(r"cast p (\d+)", ir)
        self.assertIsNotNone(match, ir)
        self.assertNotEqual(int(match.group(1)), 0, ir)
        self.check(source)

    def test_indirect_call_arguments(self):
        self.check("""
            int32 Add(int32 left, int32 right) { return left + right; }
            int32 main() {
                var f = Add;
                if (f(20, 22) != 42) { return 1; }
                return 0;
            }
        """)

    def test_interpolated_string_parts_and_expressions(self):
        self.check("""
            int32 main() {
                string left = "ab";
                string right = "cd";
                string text = $"x{left}{right}y";
                if (text != "xabcdy") { return 1; }
                return 0;
            }
        """)

    def test_static_field_address_and_member_access(self):
        self.check("""
            class C { public static int32 v = 5; }
            int32 main() {
                if (C.v != 5) { return 1; }
                unsafe(using krt.mem;) {
                    int32* p = &C.v;
                    *p = 7;
                    int32 x = 3;
                    int32* q = &x;
                    *q = 9;
                    if (x != 9) { return 2; }
                }
                if (C.v != 7) { return 3; }
                return 0;
            }
        """)

    def test_namespace_function_call(self):
        self.check("""
            namespace Ns {
                static int32 Helper() { return 5; }
                int32 Add(int32 left, int32 right) { return left + right; }
            }
            int32 main() {
                if (Ns.Helper() != 5) { return 1; }
                if (Ns.Add(20, 22) != 42) { return 2; }
                return 0;
            }
        """)

    def test_static_method_reference_from_imported_class(self):
        self.check("""
            using System;
            int32 main() {
                unsafe(using krt.mem;) {
                    var f = Memory.Allocate;
                    void* p = f(8);
                    if (p == null) { return 1; }
                    Memory.Free(p, 8);
                }
                return 0;
            }
        """)

    def test_empty_struct_local_allocates_object(self):
        self.check("""
            struct Empty { }
            int32 Take(Empty value) { return 0; }
            int32 main() {
                Empty e;
                Empty f = new Empty();
                if (Take(f) != 0) { return 1; }
                return 0;
            }
        """)

    def test_new_struct_array_initializes_elements(self):
        self.check("""
            struct Pair { public int32 a; public int32 b; }
            struct Seeded { public int32 x = 5; }
            struct Inner { public int32 v; }
            struct Outer { public Inner inner; public int32 x; }
            int32 main() {
                Pair[] items = new Pair[1];
                items[0].a = 5;
                items[0].b = 6;
                if (items[0].a != 5 || items[0].b != 6) { return 1; }
                Pair[] more = new Pair[3];
                more[0].a = 7;
                if (more[0].a != 7) { return 2; }
                if (more[1].a != 0 || more[2].a != 0) { return 3; }
                more[1].a = 9;
                if (more[0].a != 7 || more[1].a != 9) { return 4; }
                Seeded[] seeded = new Seeded[2];
                if (seeded[0].x != 5 || seeded[1].x != 5) { return 5; }
                seeded[0].x = 11;
                if (seeded[1].x != 5) { return 6; }
                Outer[] nested = new Outer[2];
                nested[0].inner.v = 3;
                if (nested[0].inner.v != 3) { return 7; }
                if (nested[1].inner.v != 0) { return 8; }
                return 0;
            }
        """)

    def test_guard_exit_control_flow(self):
        self.check("""
            int32 ReturnThroughFinally(ref int32 log) {
                try { return 42; } finally { log += 1; }
            }
            int32 main() {
                int32 log = 0;
                if (ReturnThroughFinally(ref log) != 42) { return 1; }
                if (log != 1) { return 2; }
                return 0;
            }
        """)


if __name__ == "__main__":
    unittest.main()
