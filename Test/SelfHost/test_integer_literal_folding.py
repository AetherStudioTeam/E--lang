"""Literal-only integer expressions fold and evaluate with 64-bit semantics."""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

from Test.SelfHost.Bootstrap import ARKLINK, ROOT, Bootstrap


class IntegerLiteralFoldingTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.directory = tempfile.TemporaryDirectory(prefix="krt-integer-literal-fold-")
        cls.build = Bootstrap(Path(cls.directory.name))
        cls.compiler = cls.build.seed()

    @classmethod
    def tearDownClass(cls):
        cls.directory.cleanup()

    def compile(self, source, name, level):
        work = Path(self.directory.name) / f"{name}-O{level}"
        work.mkdir()
        path = work / "program.krt"
        path.write_text(source)
        binary = work / "program"
        env = dict(os.environ, PATH="", KAIROTE_ROOT=str(ROOT))
        result = subprocess.run([str(self.compiler), "--linker", str(ARKLINK), f"-O{level}",
                                 str(path), "-o", str(binary)], cwd=work, env=env,
                                capture_output=True, text=True, timeout=120)
        self.assertEqual(result.returncode, 0, f"{name} O{level} compile: {result.stdout}{result.stderr}")
        run = subprocess.run([str(binary)], cwd=work, capture_output=True, timeout=10)
        self.assertEqual(run.returncode, 0, f"{name} O{level}: branch {run.returncode}; {run.stderr!r}")

    def check(self, name, source):
        for level in range(4):
            with self.subTest(level=level):
                self.compile(source, name, level)

    def test_literal_shifts_match_int64_variables(self):
        self.check("literal-shifts", """
int64 Echo(int64 value) { return value; }
int32 main() {
    if ((1 << 31) != 2147483648) { return 1; }
    if ((1 << 32) != 4294967296) { return 2; }
    if ((1 << 47) != 140737488355328) { return 3; }
    if ((1 << 52) != 4503599627370496) { return 4; }
    if ((1 << 52) - 1 != 4503599627370495) { return 5; }
    if ((5 << 47) != 703687441776640) { return 6; }
    if ((15 << 47) != 2111062325329920) { return 7; }
    if (5 * 140737488355328 != 703687441776640) { return 8; }
    if (((int64)1 << 52) - 1 != 4503599627370495) { return 9; }
    int64 one = 1;
    int64 five = 5;
    int64 count = 47;
    if ((one << 47) != 140737488355328) { return 10; }
    if ((one << count) != 140737488355328) { return 11; }
    if ((five << count) != 703687441776640) { return 12; }
    if (Echo((1 << 47) - 1) != 140737488355327) { return 13; }
    return 0;
}
""")

    def test_literal_arithmetic_mul_div_mod(self):
        self.check("literal-arithmetic", """
int32 main() {
    if (256 * 1024 * 1024 * 85 / 100 != 228170137) { return 1; }
    if (65536 * 65536 != 4294967296) { return 2; }
    if (2147483647 + 1 != 2147483648) { return 3; }
    if (2147483647 * 2 != 4294967294) { return 4; }
    if (1000000007 * 1000000007 != 1000000014000000049) { return 5; }
    if ((1 << 52) / 2 != 2251799813685248) { return 6; }
    if ((1 << 52) % 10 != 6) { return 7; }
    if (((1 << 52) - 1) % 1000 != 495) { return 8; }
    if (0 - (1 << 47) != -140737488355328) { return 9; }
    int64 h = 268435456;
    if (h * 85 / 100 != 228170137) { return 10; }
    if ((h * 4) != 1073741824) { return 11; }
    return 0;
}
""")

    def test_literal_bitwise_unary_and_comparisons(self):
        self.check("literal-bitwise", """
int32 main() {
    if (((1 << 52) | 1) != 4503599627370497) { return 1; }
    if ((((1 << 52) - 1) & 65535) != 65535) { return 2; }
    if ((((1 << 52) - 1) ^ 1) != 4503599627370494) { return 3; }
    if ((1 << 47) <= 2147483647) { return 4; }
    if ((1 << 31) <= 0) { return 5; }
    if (-1 >= (1 << 47)) { return 6; }
    if (!((1 << 52) - 1 == 4503599627370495)) { return 7; }
    if (-(1 << 52) != -4503599627370496) { return 8; }
    if (~(1 << 47) != -140737488355329) { return 9; }
    if (~0 != -1) { return 10; }
    if (!0 != 1 || !5 != 0) { return 11; }
    if ((1 << 63) >= 0) { return 12; }
    if ((1 << 64) != 0 || (1 << 70) != 0) { return 13; }
    if ((-1) >> 64 != -1 || (-1) >> 70 != -1) { return 14; }
    if (((uint64)-1) >> 64 != 0 || ((uint64)-1) >> 63 != 1) { return 15; }
    if ((((uint64)-1) / 3) != 6148914691236517205) { return 16; }
    return 0;
}
""")

    def test_explicit_narrow_casts_truncate(self):
        self.check("narrow-casts", """
int32 main() {
    if (((int32)(1 << 52)) != 0) { return 1; }
    if (((int32)((1 << 52) - 1)) != -1) { return 2; }
    if (((uint32)(1 << 52)) != 0) { return 3; }
    if (((byte)(1 << 47)) != 0) { return 4; }
    if (((int16)(1 << 20)) != 0) { return 5; }
    if (((int32)((1 << 52) + 123)) != 123) { return 6; }
    if (((int64)(int32)(1 << 52)) != 0) { return 7; }
    if (((int32)1 << 31) != -2147483648) { return 8; }
    if (((int32)1 << 32) != 0) { return 9; }
    if (((uint32)1 << 31) != 2147483648) { return 10; }
    if (((int32)-1) >> 32 != -1) { return 11; }
    if (((uint32)-1) >> 32 != 0) { return 12; }
    return 0;
}
""")

    def test_ternary_constants_and_globals(self):
        self.check("ternary-globals", """
const int64 WideConst = (1 << 52) - 1;
const int32 NarrowConst = (1 << 52) - 1;
static int64 WideGlobal = 256 * 1024 * 1024 * 85 / 100;
int32 main() {
    if ((true ? (1 << 52) - 1 : 0) != 4503599627370495) { return 1; }
    if ((false ? 0 : (1 << 47)) != 140737488355328) { return 2; }
    int32 selector = 1;
    if ((selector != 0 ? (1 << 52) : 0) != 4503599627370496) { return 3; }
    selector = 0;
    if ((selector != 0 ? 0 : (1 << 52)) != 4503599627370496) { return 4; }
    if (WideConst != 4503599627370495) { return 5; }
    if (NarrowConst != -1) { return 6; }
    if (WideGlobal != 228170137) { return 7; }
    return 0;
}
""")

    def test_declared_narrow_variables_keep_32_bit_behavior(self):
        self.check("narrow-variables", """
int32 main() {
    int32 maximum = 2147483647;
    if (maximum + 1 >= 0) { return 1; }
    int32 x = 1;
    if ((x << 31) != -2147483648) { return 2; }
    int32 shifted = 1 << 31;
    if (shifted != -2147483648) { return 3; }
    uint32 large = 2147483648;
    if ((large >> 1) != 1073741824) { return 4; }
    byte zero = 0;
    byte one = 1;
    if (zero - one != -1 || -one != -1) { return 5; }
    int32 a = 1;
    uint32 b = 4000000000;
    int64 first = a + b;
    int64 second = b + a;
    if (first != 4000000001 || second != 4000000001) { return 6; }
    return 0;
}
""")


if __name__ == "__main__":
    unittest.main()
