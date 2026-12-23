"""The C-written compiler must check native managed-array accesses.

Re.KrtC rejects constant out-of-bounds indices during semantic analysis, while
the SelfHost compiler has no compile-time constant bounds check and relies on
the runtime check (exit 70). Constant cases assert the Re.KrtC diagnostic,
non-constant cases keep runtime coverage, and the SelfHost test pins the
documented difference.
"""
import os
import subprocess
import tempfile
from pathlib import Path
import unittest

from Test.SelfHost.Bootstrap import KRTC

ROOT = Path(__file__).resolve().parents[2]
SELFHOST_COMPILER = Path(os.environ.get("SELFHOST_COMPILER", ROOT / "build/selfhost/stage2/program")).resolve()
LINKER = Path(os.environ.get("ARKLINK", ROOT / "build/ArkLink/ArkLink")).resolve()

CONSTANT_OUT_OF_BOUNDS_CASES = {
    "end_read": ("int32 main() { int32[] a=[7]; return a[1]; }", "Array index 1 is out of bounds (size 1)"),
    "literal_end_read": ("int32 main() { return [7][1]; }", "Array index 1 is out of bounds (size 1)"),
    "negative_write": ("int32 main() { int32[] a=[7]; a[-1]=42; return 0; }", "Array index -1 is out of bounds (size 1)"),
    "end_write": ("int32 main() { int32[] a=[7]; a[1]=42; return 0; }", "Array index 1 is out of bounds (size 1)"),
    "end_compound": ("int32 main() { int32[] a=[7]; a[1]+=1; return 0; }", "Array index 1 is out of bounds (size 1)"),
    "end_ref": ("void f(ref int32 x) { x=9; } int32 main() { int32[] a=[7]; f(ref a[1]); return 0; }", "Array index 1 is out of bounds (size 1)"),
    "end_address": ("int32 main() { int32[] a=[7]; unsafe(using krt.mem;) { int32* p=&a[1]; return *p; } }", "Array index 1 is out of bounds (size 1)"),
}

RUNTIME_OUT_OF_BOUNDS_CASES = {
    "negative_read": "int32 main() { int32[] a=[7]; int32 i=-1; return a[i]; }",
    "read": "int32 Read(int32[] a, int32 i) { return a[i]; } int32 main() { int32[] a=[7]; return Read(a, 1); }",
    "literal_read": "int32 Read(int32 i) { return [7][i]; } int32 main() { return Read(1); }",
    "negative_write": "void Write(int32[] a, int32 i) { a[i]=42; } int32 main() { int32[] a=[7]; Write(a, -1); return 0; }",
    "write": "void Write(int32[] a, int32 i) { a[i]=42; } int32 main() { int32[] a=[7]; Write(a, 1); return 0; }",
    "compound": "void Compound(int32[] a, int32 i) { a[i]+=1; } int32 main() { int32[] a=[7]; Compound(a, 1); return 0; }",
    "ref": "void f(ref int32 x) { x=9; } void g(int32[] a, int32 i) { f(ref a[i]); } int32 main() { int32[] a=[7]; g(a, 1); return 0; }",
    "address": "int32 Read(int32[] a, int32 i) { unsafe(using krt.mem;) { int32* p=&a[i]; return *p; } } int32 main() { int32[] a=[7]; return Read(a, 1); }",
    "wide_negative": "int32 main() { int32[] a=[7]; int128 i=-1; return a[i]; }",
    "wide_unsigned": "int32 main() { int32[] a=[7]; uint128 i=(uint128)1<<100; return a[i]; }",
}


@unittest.skipUnless(KRTC.is_file(), "build the C seed first")
class SeedArrayBoundsTests(unittest.TestCase):
    def compile_run(self, name, source, expected, level):
        with tempfile.TemporaryDirectory(prefix="kairote-seed-array-bounds-") as directory:
            work = Path(directory)
            code = work / f"{name}.krt"
            program = work / name
            code.write_text(source)
            compiled = subprocess.run(
                [str(KRTC), f"-O{level}", str(code), "output", str(program)],
                cwd=work, capture_output=True, text=True, timeout=30)
            self.assertEqual(compiled.returncode, 0, compiled.stdout + compiled.stderr)
            result = subprocess.run([str(program)], capture_output=True, timeout=10)
            self.assertEqual(result.returncode, expected, result.stdout + result.stderr)

    def test_dynamic_lengths_are_evaluated_once_in_both_forms(self):
        source = '''
int32 Next(ref int32 n){n++;return n;}
int32 main(){
    int32 count=40;
    int32 first[Next(ref count)];
    int32[] second=new int32[Next(ref count)];
    int32 empty[0];byte[] none=new byte[0];
    if(first.Length!=41||second.Length!=42||count!=42){return 1;}
    if(empty.Length!=0||none.Length!=0){return 2;}
    first[40]=39;second[41]=3;
    int32 total=first[40]+second[41];
    delete first;delete second;delete empty;delete none;
    return total-42;
}
'''
        for level in (0, 2, 3):
            with self.subTest(level=level):
                self.compile_run("dynamic-length", source, 0, level)

    def test_scaled_lengths_are_checked_before_narrowing_or_multiplication(self):
        for kind, argument in (
            ("int32", "-1"),
            ("uint64", "(uint64)-1"),
            ("int64", "2305843009213693953"),
            ("int128", "-1"),
            ("uint128", "((uint128)1<<80)+3"),
        ):
            for level in (0, 2):
                with self.subTest(kind=kind, level=level):
                    source = (f"int32 Make({kind} n){{int64[] a=new int64[n];return 1;}}"
                              f"int32 main(){{return Make({argument});}}")
                    self.compile_run("overflow", source, 70, level)

    def test_invalid_size_types_are_rejected(self):
        with tempfile.TemporaryDirectory(prefix="kairote-seed-size-") as directory:
            work = Path(directory)
            code = work / "length.krt"
            for declaration in ("int32[] a=new int32[1.5]", "int32 a[1.5]", "int32[] a=new int32[-1]"):
                with self.subTest(declaration=declaration):
                    code.write_text("int32 main(){" + declaration + ";return 0;}")
                    result = subprocess.run([KRTC, code, "output", work / "program"], cwd=work,
                                            capture_output=True, text=True, timeout=30)
                    self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
                    self.assertIn("Array size", result.stdout + result.stderr)

    def test_valid_reads_writes_and_single_evaluation(self):
        source = """
int32 next(ref int32 count) { count++; return count-1; }
void increment(ref int32 value) { value++; }
int32 main() {
    int32[] values=[17,42]; int32 count=0;
    int32 first=values[next(ref count)];
    values[next(ref count)]=first;
    values[0] += 1;
    increment(ref values[1]);
    int32 result=count==2 && values[0]==18 && values[1]==18 ? 0 : 1;
    delete values; return result;
}
"""
        for level in (0, 2):
            with self.subTest(level=level):
                self.compile_run("array-bounds-valid", source, 0, level)

    def test_constant_out_of_bounds_indices_are_rejected_at_compile_time(self):
        for level in (0, 2):
            for name, (source, message) in CONSTANT_OUT_OF_BOUNDS_CASES.items():
                with self.subTest(level=level, case=name):
                    with tempfile.TemporaryDirectory(prefix="kairote-seed-constant-bounds-") as directory:
                        work = Path(directory)
                        code = work / f"{name}.krt"
                        program = work / name
                        code.write_text(source)
                        compiled = subprocess.run(
                            [str(KRTC), f"-O{level}", str(code), "output", str(program)],
                            cwd=work, capture_output=True, text=True, timeout=30)
                        output = compiled.stdout + compiled.stderr
                        self.assertEqual(compiled.returncode, 1, output)
                        self.assertIn("[KrtError]", output)
                        self.assertIn(message, output)
                        self.assertFalse(program.exists(), output)

    def test_invalid_signed_and_unsigned_indices_exit_with_bounds_status(self):
        for level in (0, 2):
            for name, source in RUNTIME_OUT_OF_BOUNDS_CASES.items():
                with self.subTest(level=level, case=name):
                    self.compile_run(name, source, 70, level)

    def test_noninteger_index_is_rejected(self):
        with tempfile.TemporaryDirectory(prefix="kairote-seed-array-index-type-") as directory:
            work = Path(directory)
            code = work / "program.krt"
            output = work / "program"
            code.write_text("int32 main() { int32[] a=[7]; return a[1.5]; }")
            result = subprocess.run([str(KRTC), "-O0", str(code), "output", str(output)],
                                    cwd=work, capture_output=True, text=True, timeout=30)
            self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertFalse(output.exists())

    def test_fixed_local_arrays_are_checked(self):
        valid = "int32 main() { int32 values[2]; values[0]=19; values[1]=23; return values[0]+values[1]==42 ? 0 : 1; }"
        invalid = "int32 get(int32 i){int32 values[2];return values[i];}int32 main(){return get(2);}"
        for level in (0, 2):
            with self.subTest(level=level, index="valid"):
                self.compile_run("fixed-array-valid", valid, 0, level)
            with self.subTest(level=level, index="past-end"):
                self.compile_run("fixed-array-past-end", invalid, 70, level)


    def test_constant_past_end_rejected_before_codegen(self):
        with tempfile.TemporaryDirectory(prefix="kairote-seed-bounds-") as directory:
            source = Path(directory) / "constant.krt"
            source.write_text("int32 main(){int32 a[2];return a[2];}")
            result = subprocess.run([KRTC, "-O2", source, "-o", source.with_suffix("")],
                                    cwd=directory, capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
            self.assertIn("out of bounds", result.stdout + result.stderr)
            self.assertFalse(source.with_suffix("").exists())


@unittest.skipUnless(SELFHOST_COMPILER.is_file() and LINKER.is_file(),
                     "build the SelfHost compiler and ArkLink first")
class SelfHostArrayBoundsTests(unittest.TestCase):
    def test_constant_out_of_bounds_indices_rely_on_runtime_checks(self):
        env = dict(os.environ, PATH="", KAIROTE_ROOT=str(ROOT))
        for level in (0, 2):
            for name, (source, _) in CONSTANT_OUT_OF_BOUNDS_CASES.items():
                with self.subTest(level=level, case=name):
                    with tempfile.TemporaryDirectory(prefix="kairote-selfhost-constant-bounds-") as directory:
                        work = Path(directory)
                        code = work / f"{name}.krt"
                        program = work / name
                        code.write_text(source)
                        compiled = subprocess.run(
                            [str(SELFHOST_COMPILER), "--linker", str(LINKER), f"-O{level}", str(code), "-o", str(program)],
                            cwd=work, env=env, capture_output=True, text=True, timeout=60)
                        self.assertEqual(compiled.returncode, 0, compiled.stdout + compiled.stderr)
                        result = subprocess.run([str(program)], capture_output=True, timeout=10)
                        self.assertEqual(result.returncode, 70, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
