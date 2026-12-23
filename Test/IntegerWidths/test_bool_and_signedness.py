"""BOOL normalization and mixed-signedness comparison regressions on the Kro X86 backend."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
COMPILER = Path(os.environ.get("KRTC", ROOT / "Re.KrtC/build/KrtC")).resolve()


class BoolAndSignedness(unittest.TestCase):
    def compile_run(self, source, level=0):
        with tempfile.TemporaryDirectory(prefix="kairote-bool-signed-") as directory:
            path = Path(directory)
            code = path / "Main.krt"
            binary = path / "Main"
            code.write_text(source)
            compiled = subprocess.run(
                [str(COMPILER), f"-O{level}", str(code), "output", str(binary)],
                cwd=path, capture_output=True, text=True, timeout=30,
            )
            messages = compiled.stdout + compiled.stderr
            self.assertNotIn("AddressSanitizer", messages)
            self.assertNotIn("runtime error:", messages)
            self.assertEqual(compiled.returncode, 0, messages + "\n" + source)
            self.assertTrue(binary.is_file(), messages)
            result = subprocess.run([str(binary)], capture_output=True, timeout=10)
            self.assertEqual(result.returncode, 0, f"check {result.returncode}\n{source}\n{result.stderr!r}")

    def check_program(self, source, levels=(0, 3)):
        for level in levels:
            with self.subTest(optimization=level):
                self.compile_run(source, level)

    def test_bool_values_normalize_to_zero_or_one(self):
        self.check_program("""
static bool G = 5;
class Box { public bool flag; }
int FromInt(int32 x) { return x; }
bool BoolFromInt(int32 x) { return x; }
int GetBool(bool p) { return p; }
bool EchoBool(bool p) { return p; }
int ManyBool(bool a, bool b, bool c, bool d, bool e, bool f, bool g, bool h) {
    return (int)a + (int)b + (int)c + (int)d + (int)e + (int)f + (int)g + (int)h;
}
int main() {
    bool b = 5;
    if ((int)b != 1) return 1;
    if (b != true) return 2;
    if (b == false) return 3;
    if (!b) return 4;
    b = -7;
    if ((int)b != 1 || b == false) return 5;
    b = 0;
    if ((int)b != 0 || b == true) return 6;
    bool c = 7;
    bool d = 9;
    if (c != d || !(c == d) || (int)c != 1 || (int)d != 1) return 7;
    if (c + 1 != 2 || (int)c + (int)c != 2 || b + 1 != 1) return 8;
    if (FromInt(5) != 5) return 9;
    if ((int)BoolFromInt(7) != 1 || BoolFromInt(7) != true) return 10;
    if ((int)BoolFromInt(-9) != 1 || (int)BoolFromInt(0) != 0) return 11;
    if (GetBool(5) != 1 || GetBool(-1) != 1 || GetBool(0) != 0) return 12;
    if ((int)EchoBool(5) != 1 || EchoBool(5) != true || EchoBool(0) != false) return 13;
    if (ManyBool(5, 0, -1, 2, 0, 9, 0, 3) != 5) return 14;
    bool[] arr = new bool[4];
    arr[0] = 5;
    arr[1] = 0;
    arr[2] = -2;
    arr[3] = 2;
    if ((int)arr[0] != 1 || (int)arr[1] != 0 || (int)arr[2] != 1 || (int)arr[3] != 1) return 15;
    if (arr[0] != true || arr[1] == true || arr[2] != arr[0]) return 16;
    Box box = new Box();
    box.flag = 5;
    if ((int)box.flag != 1 || box.flag != true) return 17;
    box.flag = 0;
    if ((int)box.flag != 0 || box.flag == true) return 18;
    box.flag = -3;
    if ((int)box.flag != 1 || box.flag == false) return 19;
    if ((int)G != 1 || G != true) return 20;
    if ((bool)0.0 || !(bool)2.5 || (bool)-0.0 || !(bool)(-0.25)) return 21;
    return 0;
}
""")

    def test_mixed_signedness_compare_uses_common_type(self):
        self.check_program("""
int main() {
    int64 a = -1;
    uint32 b = 1;
    if (!(a < b)) return 1;
    if (a > b || a == b || a >= b) return 2;
    if (!(a != b) || !(a <= b)) return 3;
    bool lt = a < b;
    if (!lt) return 4;
    if (a < b) {} else return 5;
    int32 c = -1;
    uint16 d = 1;
    if (!(c < d)) return 6;
    if (c > d || c == d || c >= d) return 7;
    if (!(c != d) || !(c <= d)) return 8;
    bool lt2 = c < d;
    if (!lt2) return 9;
    if (c < d) {} else return 10;
    int32 e = -1;
    uint32 f = 1;
    if (e < f) return 11;
    if (!(e > f) || e == f) return 12;
    int16 g = -1;
    uint16 h = 1;
    if (!(g > h)) return 13;
    if (g < h) return 14;
    int128 w = -1;
    uint64 u = 1;
    if (!(w < u)) return 15;
    if (w > u || w == u) return 16;
    return 0;
}
""")

    def test_narrow_unsigned_compare_converts_to_common_type(self):
        self.check_program("""
int main() {
    int16 x = -1;
    uint16 y = 65535;
    if (x != y) return 1;
    if (!(x == y)) return 2;
    if (x < y || x > y) return 3;
    if (!(x <= y) || !(x >= y)) return 4;
    bool eq = x == y;
    if (!eq) return 5;
    if (x == y) {} else return 6;
    if (x != y) return 7;
    int8 m = -1;
    uint8 n = 255;
    if (m != n || !(m == n)) return 8;
    if (m < n || m > n) return 9;
    bool eq8 = m == n;
    if (!eq8) return 10;
    uint16 u = 65535;
    int8 v = -128;
    if (u < v) return 11;
    if (!(u > v) || u == v) return 12;
    int16 p = 32767;
    uint16 q = 32768;
    if (!(p < q) || p > q || p == q) return 13;
    uint32 r = 4294967295;
    int32 s = -1;
    if (r != s || !(r == s)) return 14;
    if (r < s || r > s) return 15;
    bool eq32 = r == s;
    if (!eq32) return 16;
    uint8 a2 = 200;
    int8 b2 = -56;
    if (a2 != b2 || !(a2 == b2)) return 17;
    if (a2 < b2 || a2 > b2) return 18;
    return 0;
}
""")

    def test_rotated_tail_backedge_compare_uses_common_type(self):
        self.check_program("""
int Countdown(int64 a, uint32 b, int32 n) {
    if (a < b) return n;
    if (n <= 0) return -1;
    return Countdown(a - 1, b, n - 1);
}
int NarrowEq(int16 a, uint16 b, int32 n) {
    if (a == b) return n;
    if (n <= 0) return -1;
    return NarrowEq(a - 1, b, n - 1);
}
int main() {
    if (Countdown(1, 0, 5) != 3) return 1;
    if (NarrowEq(0, 65535, 4) != 3) return 2;
    return 0;
}
""")


if __name__ == "__main__":
    unittest.main()
