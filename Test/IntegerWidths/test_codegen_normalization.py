"""BOOL/CHAR normalization, FLOAT32 remainder and narrow stack parameter regressions."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
COMPILER = Path(os.environ.get("KRTC", ROOT / "Re.KrtC/build/KrtC")).resolve()


class CodegenNormalization(unittest.TestCase):
    def compile(self, source, level=0):
        directory = tempfile.TemporaryDirectory(prefix="kairote-codegen-norm-")
        self.addCleanup(directory.cleanup)
        path = Path(directory.name)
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
        return binary

    def check_program(self, source, levels=(0, 3)):
        for level in levels:
            with self.subTest(optimization=level):
                binary = self.compile(source, level)
                result = subprocess.run([str(binary)], capture_output=True, timeout=10)
                self.assertEqual(result.returncode, 0, f"check {result.returncode}\n{source}\n{result.stderr!r}")

    def check_exit(self, source, expected, levels=(0, 3)):
        for level in levels:
            with self.subTest(optimization=level):
                binary = self.compile(source, level)
                result = subprocess.run([str(binary)], capture_output=True, timeout=10)
                self.assertEqual(result.returncode, expected,
                                 f"exit {result.returncode} != {expected}\n{source}\n{result.stderr!r}")

    def test_char_values_normalize_to_unsigned_byte(self):
        self.check_program("""
class Box { public char c; }
static char G = 300;
char EchoChar(char c) { return c; }
int GetChar(char c) { return c; }
int ManyChar(char a, char b, char c, char d, char e, char f, char g, char h) {
    return (int)a + (int)b + (int)c + (int)d + (int)e + (int)f + (int)g + (int)h;
}
int main() {
    char c = 300;
    if ((int)c != 44) return 1;
    c = -1;
    if ((int)c != 255) return 2;
    c = (char)65.5;
    if ((int)c != 65) return 3;
    if ((int)(char)300 != 44) return 4;
    if ((int)(char)-1 != 255) return 5;
    if ((int)(char)65.5 != 65) return 6;
    if ((int)(char)-1.5 != 255) return 7;
    if ((int)EchoChar(300) != 44) return 8;
    if ((int)EchoChar(-1) != 255) return 9;
    if ((int)GetChar(300) != 44) return 10;
    if (ManyChar(300, -1, 65, 256, 0, 1, 2, 3) != 370) return 11;
    char[] arr = new char[4];
    arr[0] = 300;
    arr[1] = -1;
    arr[2] = 65;
    arr[3] = 'A';
    if ((int)arr[0] != 44 || (int)arr[1] != 255 || (int)arr[2] != 65 || (int)arr[3] != 65) return 12;
    Box box = new Box();
    box.c = 300;
    if ((int)box.c != 44) return 13;
    box.c = -1;
    if ((int)box.c != 255) return 14;
    if ((int)G != 44) return 15;
    G = 400;
    if ((int)G != 144) return 16;
    return 0;
}
""")

    def test_bool_values_normalize_to_zero_or_one(self):
        self.check_program("""
class FlagBox { public bool flag; }
static bool GB = 5;
bool EchoBool(bool b) { return b; }
int main() {
    bool b = 5;
    if ((int)b != 1) return 1;
    b = 0;
    if ((int)b != 0) return 2;
    b = -7;
    if ((int)b != 1) return 3;
    bool[] arr = new bool[3];
    arr[0] = 5;
    arr[1] = 0;
    arr[2] = -1;
    if ((int)arr[0] != 1 || (int)arr[1] != 0 || (int)arr[2] != 1) return 4;
    FlagBox box = new FlagBox();
    box.flag = 5;
    if ((int)box.flag != 1) return 5;
    if ((int)GB != 1) return 6;
    GB = 0;
    if ((int)GB != 0) return 7;
    if ((int)EchoBool(5) != 1) return 8;
    if ((int)(bool)2.5 != 1) return 9;
    if ((int)(bool)-0.0 != 0) return 10;
    return 0;
}
""")

    def test_bool_and_char_returns_normalize_at_abi_boundary(self):
        self.check_exit("bool main() { return 5; }", 1)
        self.check_exit("bool main() { return -7; }", 1)
        self.check_exit("bool main() { return 0; }", 0)
        self.check_exit("bool main() { return (bool)2.5; }", 1)
        self.check_exit("bool main() { return (bool)-0.0; }", 0)
        self.check_exit("char main() { return (char)65.5; }", 65)
        self.check_exit("char main() { return (char)-1.5; }", 255)
        self.check_exit("int8 main() { return 300; }", 44)
        self.check_exit("uint8 main() { return -1; }", 255)
        self.check_program("""
char CharReturn() { return 300; }
char CharFloatReturn() { return (char)65.5; }
bool BoolReturn() { return 5; }
int main() {
    if ((int)CharReturn() != 44) return 1;
    if ((int)CharFloatReturn() != 65) return 2;
    if ((int)BoolReturn() != 1) return 3;
    return 0;
}
""")

    def test_bool_parameters_normalize_on_entry_and_tail_calls(self):
        self.check_program("""
bool Flip(bool b, int32 n) {
    if (n <= 0) return b;
    return Flip(!b, n - 1);
}
int ManyBool(bool a, bool b, bool c, bool d, bool e, bool f, bool g, bool h) {
    return (int)a + (int)b + (int)c + (int)d + (int)e + (int)f + (int)g + (int)h;
}
int main() {
    if (Flip(true, 3) || !Flip(true, 2)) return 1;
    if (ManyBool(5, 0, -1, 2, 0, 9, 0, 3) != 5) return 2;
    return 0;
}
""")

    def test_narrow_stack_parameters_extend_in_returns_twice_functions(self):
        self.check_program("""
int64 Extend(int32 x) {
    try { throw 1; } catch (int32 e) { }
    return (int64)x;
}
int64 ExtendUnsigned(uint32 x) {
    try { throw 1; } catch (int32 e) { }
    return (int64)x;
}
int64 ExtendNarrow(int8 a, uint16 b, int32 c) {
    try { throw 1; } catch (int32 e) { }
    return (int64)a + (int64)b + (int64)c;
}
int main() {
    int32 a = 2147483647;
    int32 b = 1;
    if (Extend(a + b) != -2147483648) return 1;
    uint32 ua = 4294967295;
    uint32 ub = 1;
    if (ExtendUnsigned(ua + ub) != 0) return 2;
    if (ExtendUnsigned(ua) != 4294967295) return 3;
    if (ExtendNarrow((int8)200, (uint16)65535, -1) != 65478) return 4;
    return 0;
}
""")

    def test_float32_remainder_keeps_binary32_carrier(self):
        self.check_program("""
bool FmodRounded(float a, float b) { return (a % b) == (float)(a % b); }
int main() {
    if (!FmodRounded(1e30f, 3.0f)) return 1;
    if (!FmodRounded(16777217.0f, 3.0f)) return 2;
    float a = 1e30f;
    float b = 3.0f;
    if ((a % b) != (float)(a % b)) return 3;
    float r = a % b;
    if (r != (float)(a % b)) return 4;
    if (!FmodRounded(-1e30f, 3.0f)) return 5;
    return 0;
}
""")


if __name__ == "__main__":
    unittest.main()
