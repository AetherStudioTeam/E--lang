"""Regression coverage for nullable array coalescing in the semantic analyzer."""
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


class NullableArrayCoalescing(unittest.TestCase):
    def check(self, source, expected_exit=0, error=None, flags=()):
        with tempfile.TemporaryDirectory(prefix="kairote-nullable-array-") as directory:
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

    def test_nullable_array_fallback_assigns_to_plain_and_nullable_targets(self):
        for level in (0, 2):
            with self.subTest(optimization=level):
                self.check("""
                    int main() {
                        int[]? a = null;
                        int[] b = a ?? [1, 2];
                        if (b[0] != 1 || b[1] != 2) return 1;
                        int[]? c = a ?? [3, 4];
                        if (c[0] != 3 || c[1] != 4) return 2;
                        return 0;
                    }
                """, flags=(f"-O{level}",))

    def test_nullable_array_fallback_keeps_element_width(self):
        self.check("""
            int main() {
                byte[]? a = null;
                byte[] b = a ?? [1, 2];
                if (b[0] != 1 || b[1] != 2) return 1;
                int64[]? wide = null;
                int64[] values = wide ?? [3, 4];
                if (values[0] != 3 || values[1] != 4) return 2;
                return 0;
            }
        """)

    def test_nullable_array_coalescing_preserves_nullability(self):
        self.check("""
            int main() {
                int[]? a = null;
                int[]? c = null;
                int[]? b = a ?? c;
                if (b != null) return 1;
                c = [5, 6];
                b = a ?? c;
                if (b == null || b[0] != 5 || b[1] != 6) return 2;
                return 0;
            }
        """)
        self.check("""
            int main() {
                int[]? a = null;
                int[]? c = null;
                int[] b = a ?? c;
                return 0;
            }
        """, error="Nullable pointer must be narrowed before use")
        self.check("""
            int main() {
                int[]? a = null;
                int[] b = a ?? null;
                return 0;
            }
        """, error="Nullable pointer must be narrowed before use")

    def test_nullable_array_coalescing_with_plain_fallback(self):
        self.check("""
            int main() {
                int[]? a = null;
                int[] fallback = [7, 8];
                int[] b = a ?? fallback;
                if (b[0] != 7 || b[1] != 8) return 1;
                a = [9, 10];
                b = a ?? fallback;
                if (b[0] != 9 || b[1] != 10) return 2;
                return 0;
            }
        """)

    def test_nullable_pointer_coalescing_clears_nullability(self):
        self.check("""
            int main() {
                unsafe(using krt.mem;) {
                    int value = 7;
                    int*? p = null;
                    int* q = p ?? &value;
                    if (*q != 7) return 1;
                    return 0;
                }
            }
        """)
        self.check("""
            int main() {
                unsafe(using krt.mem;) {
                    int*? p = null;
                    int*? r = null;
                    int* s = p ?? r;
                    return 0;
                }
            }
        """, error="Nullable pointer must be narrowed before use")


if __name__ == "__main__":
    unittest.main()
