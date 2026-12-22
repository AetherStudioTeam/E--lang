"""Numeric conversions must agree across the two native targets and optimization levels."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
COMPILER = Path(os.environ.get("KRTC", ROOT / "Re.KrtC/build/KrtC")).resolve()
FIXTURES = ROOT / "Test/SelfHost/fixtures/numeric"


class NumericConversions(unittest.TestCase):
    def compile_case(self, source, level=0, diagnostic=None, ir=False):
        with tempfile.TemporaryDirectory(prefix="kairote-numbers-") as directory:
            path = Path(directory)
            output = path / ("Main.ir" if ir else "Main")
            (path / "Main.krt").write_text(source)
            command = [str(COMPILER), f"-O{level}", "Main.krt"]
            if ir:
                command += ["target", "ir"]
            result = subprocess.run(command + ["output", str(output)], cwd=path,
                                    text=True, capture_output=True, timeout=30)
            messages = result.stdout + result.stderr
            self.assertNotIn("AddressSanitizer", messages)
            self.assertNotIn("runtime error:", messages)
            if diagnostic:
                self.assertGreater(result.returncode, 0, messages + source)
                self.assertIn(diagnostic, messages)
                self.assertFalse(output.exists())
                return
            self.assertEqual(result.returncode, 0, messages + source)
            if ir:
                return output.read_text()
            run = subprocess.run([str(output)], cwd=path, capture_output=True, timeout=10)
            self.assertEqual(run.returncode, 0, f"check {run.returncode}: {run.stderr!r}\n{source}")

    def check_program(self, source):
        for level in (0, 3):
            with self.subTest(optimization=level):
                self.compile_case(source, level)

    def test_shared_numeric_fixtures(self):
        for name in ("literal_rounding", "arithmetic_calls_arrays_fields",
                     "ieee_comparisons_conversions", "wide_conversions", "wide_references"):
            with self.subTest(fixture=name):
                self.check_program((FIXTURES / f"{name}.krt").read_text())

    def test_mixed_arithmetic_and_return_types(self):
        self.check_program("""
float32 Narrow(float64 x) { return x; }
float64 Widen(float32 x) { return x; }
float64 FromInt(int32 x) { return x; }
float32 Sum(float32 x, int32 y) { return x + y; }
int main() {
    int32 n = 42;
    float64 d = n;
    float32 f = n;
    if (d != 42.0 || f != d || FromInt(n) != 42.0) return 1;
    if (Narrow(16777217.0) != 16777216.0 || Widen(1.25f) != 1.25) return 2;
    float32 big = 16777216.0f;
    if (big + 1.0f != big || big + 1 != big || Sum(big, 1) != big) return 3;
    if (big + 1.0 != 16777217.0 || 1.0 + big != 16777217.0) return 4;
    float64[] a = new float64[2];
    a[0] = n; a[1] = -n;
    if (a[0] != 42.0 || a[1] != -42.0) return 5;
    return 0;
}
""")

    def test_signed_zero_subnormal_and_nan_truth(self):
        self.check_program("""
int main() {
    float64 z = 0.0;
    float64 neg = -z;
    if ((bool)neg || !neg != true || 1.0 / neg >= 0.0) return 1;
    if ((bool)z || 1.0 / -neg <= 0.0) return 2;
    float64 nan = z / z;
    if (!(bool)nan || !nan || nan == nan) return 3;
    float32 one = 1.0f;
    if (!(bool)one || (int)(bool)4.25 != 1) return 4;
    if (!(bool)5e-324 || !(bool)1e-45f || !(bool)-0.25) return 5;
    return 0;
}
""")

    def test_logical_operations_short_circuit_and_return_boolean_values(self):
        self.check_program("""
int Touch(ref int count) { count++; return 2; }
int main() {
    int count = 0;
    if ((int)(true || Touch(ref count)) != 1 || count != 0) return 1;
    if ((int)(false && Touch(ref count)) != 0 || count != 0) return 2;
    if ((int)(true && Touch(ref count)) != 1 || count != 1) return 3;
    if ((int)(false || 0.5) != 1 || (int)(true && -0.0) != 0) return 4;
    int128 wide = (int128)1 << 100;
    if ((int)(false || wide) != 1) return 5;
    return 0;
}
""")

    def test_float_to_integer_truncates_before_width_normalization(self):
        self.check_program("""
int main() {
    float64 large = 18446744073709551616.0;
    if ((int16)large != 0 || (uint32)large != 0) return 1;
    if ((int64)(large + 4096.0) != 4096 || (int16)(-large - 4096.0) != -4096) return 2;
    if ((int8)-129.75 != 127 || (uint64)-10.5 != (uint64)-10) return 3;
    return 0;
}
""")

    def test_zero_divisor_uses_the_promoted_operand_type(self):
        self.check_program("""
static float32 inf = 1.0f / 0;
float64 Divide(float64 x) { return x / 0; }
int main() {
    float64 invalid = 2.5 % 0;
    if (!(inf > 1e38) || !(Divide(-1.0) < -1e308)) return 1;
    if (invalid == invalid || Divide(0.0) == Divide(0.0)) return 2;
    return 0;
}
""")
        for operator in ("/", "%"):
            with self.subTest(operator=operator):
                self.compile_case(f"int main() {{ return 1 {operator} 0; }}", diagnostic="Division by zero")

    def test_wide_casts_and_rounding_ties(self):
        self.check_program("""
int main() {
    float64 x = 13835058055282163712.0;
    if ((uint64)x != (uint64)13835058055282163712) return 1;
    float64 y = 1267650600228229401496703205376.0;
    if ((int128)-y != -((int128)1 << 100) || (uint128)y != ((uint128)1 << 100)) return 2;
    if ((uint66)73786976294838206464.0 != 0 || (int128)-5.75f != -5) return 3;
    uint128 start = (uint128)1 << 117;
    uint128 half = start + ((uint128)1 << 64);
    if ((float64)half != (float64)start) return 4;
    if ((float64)(half + 1) != (float64)(start + ((uint128)1 << 65))) return 5;
    int128 neg = -((int128)1 << 100);
    int128 mid = neg - ((int128)1 << 76);
    if ((float32)mid != (float32)neg) return 6;
    if ((float32)(mid - 1) != (float32)(neg - ((int128)1 << 77))) return 7;
    return 0;
}
""")

    def test_remainder_truncates_quotient_preserves_sign_and_handles_special_values(self):
        self.check_program("""
float64 Rem(float64 x, float64 y) { return x % y; }
int main() {
    float64 z = 0.0;
    float64 inf = 1.0 / z;
    if (Rem(-5.5, 2.0) != -1.5 || Rem(5.5, -2.0) != 1.5) return 1;
    if (1.0 / Rem(-6.0, 2.0) >= 0.0 || 1.0 / Rem(-z, 3.0) >= 0.0) return 2;
    if (Rem(-2.5, inf) != -2.5 || Rem(inf, 1.0) == Rem(inf, 1.0)) return 3;
    if (Rem(1.0, z) == Rem(1.0, z) || Rem(z / z, 5.0) == 0.0) return 4;
    if (Rem(1.5e-323, 1e-323) != 5e-324) return 5;
    int i = 0;
    while (i < 20) {
        if (Rem(1267650600228229401496703205376.0, 3.0) != 1.0) return 6;
        i++;
    }
    if (5.25f % 2 != 1.25f || 5 % 2.25 != 0.5) return 7;
    return 0;
}
""")

    def test_suffixes_leading_dot_and_hex_digits(self):
        self.check_program("""
int main() {
    if (.5f != 0.5 || 01.25F != 1.25 || 1F != 1.0 || 05e-1 != .5) return 1;
    if (0xFF != 255 || 0xf != 15 || 0x1e != 30 || 0b101 != 5) return 2;
    if (16777217f != 16777216.0 || 16777217.0 == 16777216.0) return 3;
    return 0;
}
""")

    def test_incomplete_exponents(self):
        for literal in ("1e", "1e+", "1E-", "1.0ef", ".3e+", "0.8e-"):
            with self.subTest(literal=literal):
                self.compile_case(f"int main() {{ float64 x = {literal}; return 0; }}",
                                  diagnostic="invalid floating-point literal")

    def test_reject_float_bitwise_operands(self):
        for expression in ("x & 1", "1 | x", "x ^ 1", "x << 1", "1 >> x", "~x"):
            with self.subTest(expression=expression):
                self.compile_case("int main() { float64 x = 1.5; return (int)(" + expression + "); }",
                                  diagnostic="Bitwise")

    def test_static_values_match_runtime_precision(self):
        self.check_program("""
static float64 remainder = -5.5 % 2.0;
static float64 sum = 16777216.0f + 1.0f;
static float64 narrowed = (float32)16777217.0;
static float64 quotient = 5 / 2;
static float64 infinity = -1.0 / 0.0;
static float32 invalid = 0.0f / 0.0f;
static float64 negative = -0.0;
static bool greater = 1.5 > 1.0 && 9 > 3;
static float64 choice = 3 < 4 ? 1.25 : 2.5;
static int32 whole = (int32)-3.75;
static uint128 wide = (uint128)1267650600228229401496703205376.0;
int main() {
    if (remainder != -1.5 || sum != 16777216.0 || narrowed != sum) return 1;
    if (quotient != 2.0 || whole != -3 || wide != ((uint128)1 << 100)) return 2;
    if (!(infinity < -1e300) || invalid == invalid || !(1.0 / negative < 0.0)) return 3;
    if (!greater || choice != 1.25) return 4;
    return 0;
}
""")

    def test_runtime_static_initializers_keep_their_declared_widths(self):
        self.check_program("""
static uint128 unit = (uint128)1 << 100;
static uint128 wide = unit * 5 + 3;
static float64 converted = (float64)unit;
static float32 value = Init();
static float64 sum = value + 0.25;
static int32 result = (int32)(sum * 21.25);
static float32[] items = [value, sum];
float32 Init() { return 1.75f; }
int main() {
    if (wide != ((uint128)5 << 100) + 3 || converted != 1267650600228229401496703205376.0) return 1;
    if (sum != 2.0 || result != 42 || items[0] != 1.75f || items[1] != 2.0f) return 2;
    return 0;
}
""")

    def test_array_width_must_match_existing_storage(self):
        for body in ("float32[] a = new float64[2];",
                     "uint16[] a = new uint64[2];",
                     "int64[] a = new int64[2]; int16[] b = a;",
                     "int64[] a = new int64[2]; a = new int16[2];",
                     "Box b = new Box(); b.data = new float64[2];",
                     "float64[] a = new float64[2]; Read(a);"):
            with self.subTest(body=body):
                self.compile_case("class Box { public float32[] data; } "
                                  "float32 Read(float32[] a) { return a[0]; } "
                                  "int main() {" + body + " return 0; }",
                                  diagnostic="Array element type")
        for body in ("int32[] a = [1, 2.5];", "int32[] a = new int32[1]; a[0] = 1.5;"):
            with self.subTest(body=body):
                self.compile_case("int main() {" + body + " return 0; }", diagnostic="explicit cast")

    def test_array_and_scalar_slots_are_distinct(self):
        for body, diagnostic in (("int[] a = 2;", "requires an array"),
                                 ("int[] a = (int)1;", "requires an array"),
                                 ("int x = (int[])0;", "array to a scalar"),
                                 ("int16[] a = (int32[])0;", "Array element type"),
                                 ("Read((int)1);", "requires an array"),
                                 ("int[] a = [1, 2]; a[0] = a;", "array to a scalar"),
                                 ("int[] a = [1, 2]; int[] b = [a];", "array to a scalar"),
                                 ("int[] a = [1, 2]; a[0] += a;", "requires a scalar"),
                                 ("int[] a = [1, 2]; a[0.5] += 1;", "index must be an integer"),
                                 ("int[] a = [1, 2]; int x = a[a];", "index must be an integer"),
                                 ("int[] a = [1, 2]; int x = 1 + a;", "requires a scalar"),
                                 ("int[] a = [1, 2]; int x = ~a;", "requires a scalar"),
                                 ("int[] a = [1, 2]; int x = a << 1;", "Bitwise"),
                                 ("int x = new int[3];", "array to a scalar"),
                                 ("int[] a = new int[1]; Read(a[0]);", "requires an array"),
                                 ("Box b = new Box(); b.n = 1.5;", "explicit cast")):
            with self.subTest(body=body):
                self.compile_case("class Box { public int n; } int Read(int[] a) { return a[0]; } "
                                  "int main() {" + body + " return 0; }", diagnostic=diagnostic)
        self.compile_case("int main() { int[] a = [1, 2]; return a; }", diagnostic="array to a scalar")

    def test_array_view_inference_and_conditional_literal_storage(self):
        self.check_program("""
void Inc(ref int32 n) { n++; }
void Touch(int32[] a) { Inc(ref a[1]); }
int main() {
    int32[] values = [1, 41];
    var view = (int32[])values;
    Touch(view);
    if (view[1] != 42 || values[1] != 42) return 1;
    float32[] chosen = values[0] == 1 ? [1, 2.5] : [2, 3.5];
    if (chosen.Length != 2 || chosen[1] != 2.5f) return 2;
    return 0;
}
""")

    def test_array_reassignment_invalidates_previous_length(self):
        self.check_program("""
int main() {
    int[] a = new int[1];
    a = new int[2];
    a[1] = 42;
    if (a.Length != 2 || a[1] != 42) return 1;
    return 0;
}
""")

    def test_inferred_array_types_and_converted_literals(self):
        self.check_program("""
float32 Read(float32[] a) { return a[1]; }
int main() {
    int n = 2;
    var a = new float64[n];
    var alias = a;
    alias[1] = 3.5;
    if (a[1] != 3.5 || alias.Length != 2) return 1;
    var numbers = [1, 2.5];
    if (numbers[0] != 1.0 || numbers[1] != 2.5 || numbers.Length != 2) return 2;
    float32[] small = [1, 2.25];
    if (Read(small) != 2.25 || Read([1, 3.25]) != 3.25) return 3;
    small = [1, 4.25];
    if (small[1] != 4.25) return 4;
    return 0;
}
""")

    def test_signed_literal_bounds_before_truncation(self):
        for declaration in ("int8 x = -129;", "uint8 x = -1;", "int8 x = +128;", "int8 x = -(-128);",
                            "int128 x = -170141183460469231731687303715884105729;"):
            for static in (False, True):
                with self.subTest(declaration=declaration, static=static):
                    source = ("static " + declaration + " int main() { return 0; }" if static else
                              "int main() { " + declaration + " return 0; }")
                    self.compile_case(source, diagnostic="outside the range")
        self.check_program("""
static int8 low = -128;
int main() {
    uint8 zero = -0;
    int8 wrapped = (int8)-129;
    int128 lowest = -170141183460469231731687303715884105728;
    if (lowest != ((int128)1 << 127) || zero != 0 || wrapped != 127 || low != -128) return 1;
    return 0;
}
""")

    def test_ref_field_evaluates_receiver_once_and_requires_writable_storage(self):
        self.check_program("""
class Box { public int x; }
void Set(ref int x) { x = 5; }
Box Get(Box b, ref int count) { count++; return b; }
int main() {
    Box b = new Box();
    int count = 0;
    Set(ref Get(b, ref count).x);
    if (b.x != 5 || count != 1) return 1;
    return 0;
}
""")
        for body, diagnostic in (("int[] a = new int[2]; Set(ref a.Length);", "read-only"),
                                 ("Box b = new Box(); Set(ref b.data);", "scalar slot"),
                                 ("Box b = new Box(); Set(ref b.wide);", "match exactly")):
            with self.subTest(body=body):
                self.compile_case("class Box { public int[] data; public int64 wide; } "
                                  "void Set(ref int x) { x = 5; } "
                                  "int main() {" + body + " return 0; }", diagnostic=diagnostic)

    def test_ir_names_include_float_and_address_operations(self):
        ir = self.compile_case("""
int Inc(int a) { return a + 1; }
int main() {
    unsafe(using krt.mem;) {
        int* p = stackalloc int[1];
        let f: fn(int) -> int = &Inc;
        float64 x = 5.0;
        float64* q = &x;
        p[0] = f(1);
        if (*q + 1.0 % 2.0 < 3.0) return 1;
    }
    return 0;
}
""", ir=True)
        for op in ("stackalloc", "address_of", "call_indirect", "fadd", "fmod", "flt"):
            self.assertIn(f" = {op} ", ir)


if __name__ == "__main__":
    unittest.main()
