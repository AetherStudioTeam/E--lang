"""Regression coverage for the x86-64 NASM assembly backend."""
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]


def find_compiler():
    candidates = [os.environ.get("KRTC"), str(ROOT / "Re.KrtC/build/KrtC"), str(ROOT / "build/Re.KrtC/KrtC")]
    for candidate in candidates:
        if candidate:
            path = Path(candidate).resolve()
            if path.is_file() and os.access(path, os.X_OK):
                return path
    return None


COMPILER = find_compiler()


CORE_SOURCE = r'''
int calc(int a) {
    a = a + 5;
    a += 2;
    return a;
}
int sum8(int a, int b, int c, int d, int e, int f, int g, int h) {
    return a + b + c + d + e + f + g + h;
}
static int g = 10;
static int gs(int x) { return g + x; }
int main() {
    int c = calc(10);
    if (c != 17) return 1;
    int s8 = sum8(1, 2, 3, 4, 5, 6, 7, 8);
    if (s8 != 36) return 2;
    int8 i8 = 127;
    i8 = i8 + 1;
    if (i8 != -128) return 3;
    uint8 u8 = 250;
    u8 = u8 + 10;
    if (u8 != 4) return 4;
    int16 i16 = 32767;
    i16 = i16 + 1;
    if (i16 != -32768) return 5;
    int32 i32 = 2147483647;
    i32 = i32 + 1;
    if (i32 != -2147483648) return 6;
    int neg = -5;
    if (neg / 2 != -2) return 7;
    if (neg % 3 != -2) return 8;
    uint32 up = 4000000000;
    if (up > 3000000000 ? false : true) return 9;
    int sh = 1 << 31;
    if (sh != -2147483648) return 10;
    int sr = -8 >> 1;
    if (sr != -4) return 11;
    uint32 ur = 2147483648;
    ur = ur >> 1;
    if (ur != 1073741824) return 12;
    int shbig = 1 << 40;
    if (shbig != 0) return 13;
    g = g + 5;
    if (gs(3) != 18) return 14;
    int shadow = gs(1);
    {
        int g = 7;
        g = g + 1;
        if (g != 8) return 15;
    }
    if (gs(1) != 16) return 16;
    double d = 7.5;
    if (!(d > 7.0 && d <= 7.5 && d != 8.0)) return 17;
    float32 f = 1.5;
    if (!(f < 2.0 && f == 1.5)) return 18;
    if ((int)(-3.75) != -3) return 19;
    if ((float64)5 != 5.0) return 20;
    double m = 7.5 % 2.0;
    if (m != 1.5) return 21;
    return 0;
}
'''


CONTROL_SOURCE = r'''
int deep(int n, int acc) {
    if (n <= 0) return acc;
    return deep(n - 1, acc + n);
}
int mix(int a, int b, int c, int d, int e, int f, int g, int h) {
    int x = a * b + c * d + e * f + g * h;
    int y = (a + b) * (c + d) + (e + f) * (g + h);
    int z = x + y;
    int w = (x - y) * (x + y);
    return z + w % 97 + (x > y ? 3 : 5);
}
int main() {
    int r = deep(10, 0);
    if (r != 55) return 1;
    int m = mix(1, 2, 3, 4, 5, 6, 7, 8);
    int x = 1 * 2 + 3 * 4 + 5 * 6 + 7 * 8;
    int y = (1 + 2) * (3 + 4) + (5 + 6) * (7 + 8);
    int z = x + y;
    int w = (x - y) * (x + y);
    int expect = z + (w % 97) + (x > y ? 3 : 5);
    if (m != expect) return 2;
    int sum = 0;
    int i = 0;
    while (i < 100) {
        sum = sum + i * i;
        i = i + 1;
    }
    if (sum != 328350) return 3;
    for (int j = 0; j < 5; j++) {
        if (j % 2 == 0) sum += j; else sum -= 1;
    }
    if (sum != 328354) return 4;
    return 0;
}
'''


CALL_SOURCE = r'''
double sumd(double a, double b, double c, double d, double e, double f, double g, double h, double i, double j) {
    return a + b + c + d + e + f + g + h + i + j;
}
int mixargs(int a, double b, int c, double d, int e, double f, int g, double h, int i, double j) {
    if (a != 1 || b != 2.0 || c != 3 || d != 4.0 || e != 5) return 1;
    if (f != 6.0 || g != 7 || h != 8.0 || i != 9 || j != 10.0) return 2;
    return (a + c + e + g + i) + (int)(b + d + f + h + j);
}
int sum10(int a, int b, int c, int d, int e, int f, int g, int h, int i, int j) {
    return a + b + c + d + e + f + g + h + i + j;
}
int main() {
    double d = sumd(1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0, 10.0);
    if (d != 55.0) return 1;
    if (mixargs(1, 2.0, 3, 4.0, 5, 6.0, 7, 8.0, 9, 10.0) != 55) return 2;
    if (sum10(1, 2, 3, 4, 5, 6, 7, 8, 9, 10) != 55) return 3;
    return 0;
}
'''


GLOBAL_SOURCE = r'''
static int8 g8 = -7;
static uint32 gu32 = 4000000000;
static double gd = 2.5;
static float32 gf = 1.5;
static int gi = 11;
int bump(int x) {
    gi += x;
    g8 += 1;
    return gi + (int)g8;
}
class S {
    public static int v = 9;
    public static int get() { v += 2; return v; }
}
int main() {
    if (g8 != -7) return 1;
    if (gu32 != 4000000000) return 2;
    if (gd != 2.5) return 3;
    if (gf != 1.5) return 4;
    gi = 12;
    int r = bump(3);
    if (r != 9 || gi != 15 || g8 != -6) return 5;
    if (S.get() != 11) return 6;
    if (S.get() != 13) return 7;
    if (S.v != 13) return 8;
    uint64 big = 12345;
    double bd = (double)big;
    if ((int)bd != 12345) return 9;
    uint64 back = (uint64)9007199254740992.0;
    if (back != 9007199254740992) return 10;
    float64 f64 = 3.25;
    float32 f32 = (float32)f64;
    if ((float64)f32 != f64) return 11;
    bool b = (bool)5;
    if (!b) return 12;
    if ((bool)0) return 13;
    return 0;
}
'''


SYSCALL_SOURCE = r'''
int main() {
    int64 r = syscall(39);
    if (r <= 0) return 1;
    return 0;
}
'''


def many_locals_source(count):
    declarations = "\n".join(f"    int v{i} = {i};" for i in range(count))
    expression = " + ".join(f"v{i}" for i in range(count))
    expected = count * (count - 1) // 2
    return (
        f"int many() {{\n{declarations}\n    return {expression};\n}}\n"
        f"int main() {{ int r = many(); if (r != {expected}) return 1; return 0; }}\n"
    )


IR_EMITTER = r'''
#include "Compiler/Backend/Asm/X86/X86Codegen.h"
#include "Compiler/Middle/Ir/Ir.h"
#include <stdio.h>
#include <string.h>

static KrtIRFunction* begin_function(KrtIRBuilder* builder, const char* name, int count,
                                     const char* const* names, const KrtTokenType* types, KrtTokenType result) {
    KrtIRParam params[4] = {{0}};
    for (int i = 0; i < count; i++) {
        params[i].name = (char*)names[i];
        params[i].type = types[i];
    }
    KrtIRFunction* function = KrtIrFunctionCreate(builder, name, count ? params : NULL, count, result);
    if (function) {
        KrtIrFunctionSetEntry(builder, function);
    }
    return function;
}

static KrtIRValue load_typed(KrtIRBuilder* builder, KrtIRValue base, int offset, int size, KrtTokenType type) {
    return KrtIrTyped(builder, KrtIrLoadPtrSized(builder, base, offset, size), type);
}

static int generate_to(KrtIRBuilder* builder, const char* path) {
    FILE* output = fopen(path, "w");
    if (!output) {
        return 2;
    }
    KrtX86Generate(output, builder->module);
    fclose(output);
    return 0;
}

static int emit_normal(const char* path) {
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    if (!builder) {
        return 2;
    }
    KrtIRModule* module = builder->module;

    const char* target_names[2] = {"a", "b"};
    const KrtTokenType target_types[2] = {TOKEN_INT64, TOKEN_INT64};
    begin_function(builder, "target", 2, target_names, target_types, TOKEN_INT64);
    KrtIRValue ta = KrtIrArg(builder, 0);
    KrtIRValue tb = KrtIrArg(builder, 1);
    KrtIRValue target_value = KrtIrAdd(builder, KrtIrMul(builder, KrtIrCast(builder, ta, TOKEN_INT64), KrtIrImm(builder, 2)), tb);
    KrtIrReturn(builder, target_value);

    const char* base_names[1] = {"base"};
    const KrtTokenType base_types[1] = {TOKEN_UINT64};
    begin_function(builder, "mem_test", 1, base_names, base_types, TOKEN_INT64);
    KrtIRValue base = KrtIrArg(builder, 0);
    KrtIRValue acc = KrtIrImm(builder, 0);
    KrtIRValue i8 = load_typed(builder, base, 0, 1, TOKEN_INT8);
    acc = KrtIrAdd(builder, acc, KrtIrCast(builder, i8, TOKEN_INT64));
    KrtIrStorePtrSized(builder, base, 8, KrtIrCast(builder, KrtIrImm(builder, -7), TOKEN_INT8), 1);
    KrtIRValue i8b = load_typed(builder, base, 8, 1, TOKEN_INT8);
    acc = KrtIrAdd(builder, acc, KrtIrCast(builder, i8b, TOKEN_INT64));
    KrtIrStorePtrSized(builder, base, 10, KrtIrCast(builder, KrtIrImm(builder, 0xBEEF), TOKEN_INT16), 2);
    KrtIRValue u16 = load_typed(builder, base, 10, 2, TOKEN_UINT16);
    acc = KrtIrAdd(builder, acc, KrtIrCast(builder, u16, TOKEN_INT64));
    KrtIrStorePtrSized(builder, base, 12, KrtIrCast(builder, KrtIrImm(builder, 0x12345678), TOKEN_INT32), 4);
    KrtIRValue i32 = load_typed(builder, base, 12, 4, TOKEN_INT32);
    acc = KrtIrAdd(builder, acc, KrtIrCast(builder, i32, TOKEN_INT64));
    KrtIRValue u32 = load_typed(builder, base, 12, 4, TOKEN_UINT32);
    acc = KrtIrAdd(builder, acc, KrtIrCast(builder, u32, TOKEN_INT64));
    KrtIRValue i16 = load_typed(builder, base, 10, 2, TOKEN_INT16);
    acc = KrtIrAdd(builder, acc, KrtIrCast(builder, i16, TOKEN_INT64));
    KrtIrArrayStoreSized(builder, base, KrtIrImm(builder, 2), KrtIrCast(builder, KrtIrImm(builder, 0x1234), TOKEN_INT16), 2);
    KrtIRValue au16 = load_typed(builder, base, 4, 2, TOKEN_UINT16);
    acc = KrtIrAdd(builder, acc, KrtIrCast(builder, au16, TOKEN_INT64));
    KrtIrArrayStoreSized(builder, base, KrtIrImm(builder, 2),
                         KrtIrCast(builder, KrtIrImm(builder, 0x0011223344556677LL), TOKEN_UINT64), 8);
    KrtIRValue u64 = load_typed(builder, base, 16, 8, TOKEN_UINT64);
    acc = KrtIrAdd(builder, acc, KrtIrCast(builder, u64, TOKEN_INT64));
    KrtIrReturn(builder, acc);

    begin_function(builder, "probe", 1, base_names, base_types, TOKEN_INT64);
    base = KrtIrArg(builder, 0);
    KrtIRValue loaded = load_typed(builder, base, 0, 4, TOKEN_INT32);
    KrtIRValue sum = KrtIrAdd(builder, KrtIrCast(builder, loaded, TOKEN_INT64), KrtIrImm(builder, 100));
    KrtIrArrayStoreSized(builder, base, KrtIrImm(builder, 1), KrtIrCast(builder, sum, TOKEN_INT32), 4);
    KrtIRValue second = load_typed(builder, base, 4, 4, TOKEN_INT32);
    KrtIrReturn(builder, KrtIrCast(builder, second, TOKEN_INT64));

    begin_function(builder, "indirect_test", 0, NULL, NULL, TOKEN_INT64);
    KrtIRValue callee = {0};
    callee.type = KRT_IR_VALUE_FUNCTION;
    callee.data.function_name = "target";
    KrtSourceType two_types[2] = {{.token = TOKEN_INT64}, {.token = TOKEN_INT64}};
    KrtFunctionType signature = {.result = {.token = TOKEN_INT64}, .parameters = two_types, .parameter_count = 2};
    KrtIRValue args[3] = {KrtIrImm(builder, 3), KrtIrImm(builder, 4), KrtIrCast(builder, KrtIrImm(builder, 0), TOKEN_UINT64)};
    KrtIRValue indirect = KrtIrCallIndirect(builder, callee, args, 3, &signature);
    KrtIrReturn(builder, indirect);

    begin_function(builder, "strings_test", 0, NULL, NULL, TOKEN_INT64);
    KrtIRValue s1 = KrtIrStringConst(builder, "a");
    KrtIRValue s2 = KrtIrStringConst(builder, "b");
    KrtIRValue cat = KrtIrStrcat(builder, s1, s2);
    KrtIRValue cat_ok = KrtIrCompare(builder, KRT_IR_NE, cat, KrtIrImm(builder, 0));
    KrtIRValue its = KrtIrIntToString(builder, KrtIrInteger((KrtUInt128)123, TOKEN_INT64));
    KrtIRValue its_ok = KrtIrCompare(builder, KRT_IR_NE, its, KrtIrImm(builder, 0));
    KrtIRValue dts = KrtIrDoubleToString(builder, KrtIrImmF(builder, 2.5));
    KrtIRValue dts_ok = KrtIrCompare(builder, KRT_IR_NE, dts, KrtIrImm(builder, 0));
    KrtIRValue pow_value = KrtIrPow(builder, KrtIrImmF(builder, 2.0), KrtIrImmF(builder, 3.0));
    KrtIRValue pow64 = KrtIrTyped(builder, pow_value, TOKEN_FLOAT64);
    KrtIRValue pow_ok = KrtIrCompare(builder, KRT_IR_FEQ, pow64, KrtIrImmF(builder, 6.0));
    KrtIRValue all_ok = KrtIrAnd(builder, KrtIrAnd(builder, cat_ok, its_ok), KrtIrAnd(builder, dts_ok, pow_ok));
    KrtIRValue failure = KrtIrSub(builder, KrtIrImm(builder, 1), KrtIrCast(builder, all_ok, TOKEN_INT64));
    KrtIrReturn(builder, failure);

    int status = generate_to(builder, path);
    KrtIrBuilderDestroy(builder);
    (void)module;
    return status;
}

static int emit_errors(const char* path) {
    int status = 0;
    {
        KrtIRBuilder* builder = KrtIrBuilderCreate();
        const char* names[1] = {"x"};
        const KrtTokenType types[1] = {TOKEN_INT64};
        begin_function(builder, "f_phi", 1, names, types, TOKEN_INT64);
        KrtIRValue values[2] = {KrtIrImm(builder, 1), KrtIrImm(builder, 2)};
        KrtIRBasicBlock* blocks[2] = {builder->current_block, builder->current_block};
        KrtIrReturn(builder, KrtIrPhi(builder, values, blocks, 2));
        status = generate_to(builder, path);
        KrtIrBuilderDestroy(builder);
    }
    if (!status) {
        KrtIRBuilder* builder = KrtIrBuilderCreate();
        const char* names[1] = {"x"};
        const KrtTokenType types[1] = {TOKEN_INT64};
        begin_function(builder, "f_addr", 1, names, types, TOKEN_UINT64);
        KrtIrReturn(builder, KrtIrAddressOf(builder, KrtIrImm(builder, 1)));
        status = generate_to(builder, path);
        KrtIrBuilderDestroy(builder);
    }
    if (!status) {
        KrtIRBuilder* builder = KrtIrBuilderCreate();
        const char* names[1] = {"x"};
        const KrtTokenType types[1] = {TOKEN_INT64};
        begin_function(builder, "f_stack", 1, names, types, TOKEN_UINT64);
        KrtIrReturn(builder, KrtIrStackAlloc(builder, KrtIrImm(builder, 4), 8));
        status = generate_to(builder, path);
        KrtIrBuilderDestroy(builder);
    }
    if (!status) {
        KrtIRBuilder* builder = KrtIrBuilderCreate();
        const char* names[1] = {"base"};
        const KrtTokenType types[1] = {TOKEN_UINT64};
        begin_function(builder, "f_wide_load", 1, names, types, TOKEN_INT64);
        KrtIRValue base = KrtIrArg(builder, 0);
        KrtIrReturn(builder, KrtIrCast(builder, KrtIrLoadPtrSized(builder, base, 0, 16), TOKEN_INT64));
        status = generate_to(builder, path);
        KrtIrBuilderDestroy(builder);
    }
    if (!status) {
        KrtIRBuilder* builder = KrtIrBuilderCreate();
        const char* names[1] = {"base"};
        const KrtTokenType types[1] = {TOKEN_UINT64};
        begin_function(builder, "f_wide_store", 1, names, types, TOKEN_INT64);
        KrtIRValue base = KrtIrArg(builder, 0);
        KrtIrStorePtrSized(builder, base, 0, KrtIrImm(builder, 1), 16);
        KrtIrReturn(builder, KrtIrImm(builder, 0));
        status = generate_to(builder, path);
        KrtIrBuilderDestroy(builder);
    }
    if (!status) {
        KrtIRBuilder* builder = KrtIrBuilderCreate();
        const char* names[1] = {"base"};
        const KrtTokenType types[1] = {TOKEN_UINT64};
        begin_function(builder, "f_wide_array", 1, names, types, TOKEN_INT64);
        KrtIRValue base = KrtIrArg(builder, 0);
        KrtIrArrayStoreSized(builder, base, KrtIrImm(builder, 0), KrtIrImm(builder, 1), 16);
        KrtIrReturn(builder, KrtIrImm(builder, 0));
        status = generate_to(builder, path);
        KrtIrBuilderDestroy(builder);
    }
    return status;
}

int main(int argc, char** argv) {
    if (argc >= 2 && strcmp(argv[1], "errors") == 0) {
        return emit_errors(argc >= 3 ? argv[2] : "/dev/null");
    }
    if (argc < 2) {
        return 64;
    }
    return emit_normal(argv[1]);
}
'''


IR_DRIVER = r'''
#include <stdint.h>
#include <stdio.h>

extern long probe(unsigned long base);
extern long mem_test(unsigned long base);
extern long indirect_test(void);
extern long strings_test(void);

static int aligned(void) {
    return (((unsigned long)__builtin_frame_address(0)) & 15u) == 0;
}

void* KrtStringConcat(void* a, void* b) {
    return (a && b && aligned()) ? (void*)1 : 0;
}

void* KrtIntToString(long value) {
    return (value == 123 && aligned()) ? (void*)1 : 0;
}

void* KrtDoubleToString(double value) {
    return (value == 2.5 && aligned()) ? (void*)1 : 0;
}

double KrtPow(double a, double b) {
    return aligned() ? a * b : 0.0;
}

int main(void) {
    int buf[2];
    buf[0] = -5;
    buf[1] = 0;
    if (probe((unsigned long)buf) != 95 || buf[1] != 95) return 1;
    unsigned long buf2[4] = {0};
    unsigned char* p = (unsigned char*)buf2;
    p[0] = (unsigned char)-5;
    long r = mem_test((unsigned long)buf2);
    int64_t exp = -5 - 7 + 48879 + 305419896 + 305419896 - 16657 + 4660 + 0x0011223344556677LL;
    if (r != exp) return 2;
    if (p[4] != 0x34 || p[5] != 0x12) return 3;
    if (p[8] != (unsigned char)-7) return 4;
    if (p[16] != 0x77 || p[17] != 0x66) return 5;
    if (indirect_test() != 10) return 6;
    if (strings_test() != 0) return 7;
    return 0;
}
'''


@unittest.skipIf(COMPILER is None, "KrtC compiler is not available")
class X86AsmBackend(unittest.TestCase):
    def run_toolchain(self):
        nasm = os.environ.get("NASM") or shutil.which("nasm")
        cc = os.environ.get("CC") or shutil.which("cc") or shutil.which("gcc")
        if platform.system() != "Linux" or not nasm or not cc:
            self.skipTest("x86-64 ELF execution requires Linux with nasm and a C compiler")
        return nasm, cc

    def compile_asm(self, source, directory, name="program"):
        source_path = directory / (name + ".krt")
        asm_path = directory / (name + ".asm")
        source_path.write_text(source)
        result = subprocess.run(
            [str(COMPILER), str(source_path), "target", "asm", "output", str(asm_path)],
            cwd=directory, capture_output=True, text=True, timeout=30,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr + "\n" + source)
        self.assertTrue(asm_path.is_file(), result.stdout + result.stderr)
        return asm_path.read_text()

    def run_asm_source(self, source, directory, name="program"):
        nasm, cc = self.run_toolchain()
        asm = self.compile_asm(source, directory, name)
        asm_path = directory / (name + ".asm")
        object_path = directory / (name + ".o")
        binary_path = directory / (name + ".bin")
        assembled = subprocess.run(
            [nasm, "-f", "elf64", str(asm_path), "-o", str(object_path)],
            cwd=directory, capture_output=True, text=True, timeout=30,
        )
        self.assertEqual(assembled.returncode, 0, assembled.stdout + assembled.stderr + "\n" + asm)
        linked = subprocess.run(
            [cc, "-nostdlib", "-no-pie", "-Wl,-e,main", str(object_path), "-o", str(binary_path)],
            cwd=directory, capture_output=True, text=True, timeout=30,
        )
        self.assertEqual(linked.returncode, 0, linked.stdout + linked.stderr + "\n" + asm)
        executed = subprocess.run([str(binary_path)], cwd=directory, capture_output=True, timeout=5)
        self.assertEqual(executed.returncode, 0, f"generated program exited with {executed.returncode}\n{asm}")

    def assert_labels_defined(self, assembly):
        labels = set(re.findall(r"^([A-Za-z_]\w*):\s*$", assembly, re.M))
        targets = re.findall(r"^\s*(?:jmp|j\w+)\s+([A-Za-z_]\w*)\s*$", assembly, re.M)
        self.assertTrue(targets, "expected branch instructions in generated assembly")
        missing = [target for target in targets if target not in labels]
        self.assertEqual(missing, [], "branch targets without labels")

    def assert_epilogue_matches_prologue(self, assembly):
        sections = re.split(r"(?m)^; Function: ", assembly)[1:]
        self.assertTrue(sections)
        for section in sections:
            name = section.splitlines()[0].strip()
            prologue = section.split("_entry:", 1)[0]
            self.assertIn("and rsp, -16", prologue, name)
            self.assertIn("mov rbp, rsp", prologue, name)
            saved = dict((reg, offset) for offset, reg in re.findall(
                r"mov \[rbp - (\d+)\], (rbx|r12|r13|r14|r15)", prologue))
            _, marker, epilogue = section.partition("_epilogue:")
            self.assertTrue(marker, name)
            restored = dict((reg, offset) for reg, offset in re.findall(
                r"mov (rbx|r12|r13|r14|r15), \[rbp - (\d+)\]", epilogue))
            if saved:
                self.assertEqual(restored, saved, name)
            self.assertIn("mov rsp, rbp", epilogue, name)
            self.assertIn("pop rbp", epilogue, name)

    def test_branches_labels_and_epilogue_restore_matching_slots(self):
        with tempfile.TemporaryDirectory(prefix="kairote-x86-shape-") as directory:
            assembly = self.compile_asm(CORE_SOURCE, Path(directory), "core")
        self.assertNotIn("%", assembly)
        self.assert_labels_defined(assembly)
        self.assert_epilogue_matches_prologue(assembly)

    def test_float_cast_narrow_and_fmod_instructions(self):
        with tempfile.TemporaryDirectory(prefix="kairote-x86-cast-") as directory:
            assembly = self.compile_asm(CORE_SOURCE, Path(directory), "core")
        for instruction in ("ucomisd", "cvtsi2sd", "cvttsd2si", "cvtsd2ss", "cvtss2sd",
                            "movsxd", "movzx", "movsx", "idiv", "fprem"):
            self.assertIn(instruction, assembly)
        self.assertNotIn("%", assembly)

    def test_globals_emitted_with_storage_and_relative_access(self):
        with tempfile.TemporaryDirectory(prefix="kairote-x86-global-") as directory:
            assembly = self.compile_asm(GLOBAL_SOURCE, Path(directory), "globals")
        self.assertIn("section .data", assembly)
        for name in ("g8", "gu32", "gd", "gf", "gi", "S__v"):
            self.assertIn(f"global {name}", assembly)
            self.assertIn(f"\n{name}:\n", assembly)
        for name in ("g8", "gi", "S__v"):
            self.assertIn(f"[rel {name}]", assembly)

    def test_syscall_emits_linux_register_convention(self):
        with tempfile.TemporaryDirectory(prefix="kairote-x86-syscall-") as directory:
            assembly = self.compile_asm(SYSCALL_SOURCE, Path(directory), "syscall")
        self.assertIn("mov rax, 0x27", assembly)
        self.assertIn("syscall", assembly)
        self.assertNotIn("%", assembly)

    def test_large_frame_does_not_truncate_temp_space(self):
        with tempfile.TemporaryDirectory(prefix="kairote-x86-frame-") as directory:
            assembly = self.compile_asm(many_locals_source(120), Path(directory), "many")
        frames = [int(value) for value in re.findall(r"sub rsp, (\d+)", assembly)]
        offsets = [int(value) for value in re.findall(r"\[rbp - (\d+)\]", assembly)]
        self.assertTrue(frames)
        self.assertTrue(offsets)
        self.assertGreaterEqual(max(offsets), 120 * 8)
        self.assertGreaterEqual(max(frames), max(offsets))

    def test_generated_programs_execute_on_linux(self):
        programs = {
            "core": CORE_SOURCE,
            "control": CONTROL_SOURCE,
            "calls": CALL_SOURCE,
            "globals": GLOBAL_SOURCE,
            "syscall": SYSCALL_SOURCE,
            "many": many_locals_source(120),
        }
        with tempfile.TemporaryDirectory(prefix="kairote-x86-run-") as directory:
            for name, source in programs.items():
                with self.subTest(program=name):
                    self.run_asm_source(source, Path(directory), name)

    @classmethod
    def setUpClass(cls):
        cls.ir_temp = tempfile.TemporaryDirectory(prefix="kairote-x86-ir-")
        cls.emitter = cls.build_ir_emitter(Path(cls.ir_temp.name))

    @classmethod
    def tearDownClass(cls):
        cls.ir_temp.cleanup()

    @classmethod
    def build_ir_emitter(cls, directory):
        cc = os.environ.get("CC") or shutil.which("cc") or shutil.which("gcc")
        if not cc:
            return None
        objects = None
        for candidate in (ROOT / "build/Re.KrtC/CMakeFiles/KrtC.dir", ROOT / "Re.KrtC/build/CMakeFiles/KrtC.dir"):
            if candidate.is_dir():
                objects = [path for path in sorted(candidate.rglob("*.o")) if path.name != "Main.c.o"]
                if objects:
                    break
        library = None
        for candidate in (ROOT / "build/ArkLink/libarklink.a", ROOT / "ArkLink/build/libarklink.a"):
            if candidate.is_file():
                library = candidate
                break
        if not objects or library is None:
            return None
        source = directory / "Emitter.c"
        binary = directory / "Emitter"
        source.write_text(IR_EMITTER)
        command = [
            cc, "-O1", "-std=gnu11",
            "-I" + str(ROOT / "Re.KrtC/src"),
            "-I" + str(ROOT / "Re.KrtC/src/Core"),
            "-I" + str(ROOT / "Re.KrtC/src/Tools"),
            "-I" + str(ROOT / "Re.KrtC/Shared"),
            "-I" + str(ROOT / "Re.KrtC/StubInclude"),
            "-I" + str(ROOT / "ArkLink/include"),
            "-I" + str(ROOT / "ArkLink/src"),
            str(source), *[str(path) for path in objects], str(library),
            "-lm", "-lpthread", "-o", str(binary),
        ]
        compiled = subprocess.run(command, cwd=directory, capture_output=True, text=True, timeout=120)
        if compiled.returncode != 0:
            raise AssertionError(compiled.stdout + compiled.stderr)
        return binary

    def require_emitter(self):
        if self.emitter is None:
            self.skipTest("KrtC object files and ArkLink library are required for IR-level tests")
        return self.emitter

    def emit_ir_asm(self, directory):
        emitter = self.require_emitter()
        asm_path = directory / "Harness.asm"
        emitted = subprocess.run([str(emitter), str(asm_path)], cwd=directory, capture_output=True, text=True, timeout=30)
        self.assertEqual(emitted.returncode, 0, emitted.stdout + emitted.stderr)
        self.assertTrue(asm_path.is_file(), emitted.stdout + emitted.stderr)
        return asm_path.read_text()

    def test_ir_lowering_shapes_for_indirect_calls_pointers_and_runtime_calls(self):
        with tempfile.TemporaryDirectory(prefix="kairote-x86-ir-") as directory:
            assembly = self.emit_ir_asm(Path(directory))
        self.assertIn("lea r11, [rel target]", assembly)
        self.assertIn("call r11", assembly)
        self.assertRegex(assembly, r"movsx rax, byte \[rcx \+ rdx\]")
        self.assertRegex(assembly, r"movzx rax, word \[rcx \+ rdx\]")
        self.assertRegex(assembly, r"movsxd rax, dword \[rcx \+ rdx\]")
        self.assertRegex(assembly, r"mov eax, dword \[rcx \+ rdx\]")
        self.assertRegex(assembly, r"mov byte \[rcx \+ rdx\], al")
        self.assertRegex(assembly, r"mov word \[rcx \+ rdx\], ax")
        self.assertRegex(assembly, r"mov dword \[rcx \+ rdx\], eax")
        self.assertRegex(assembly, r"mov \[rcx \+ rdx\], rax")
        self.assertIn("imul rdx, rdx, 4", assembly)
        for symbol in ("KrtStringConcat", "KrtIntToString", "KrtDoubleToString", "KrtPow"):
            self.assertIn(f"call {symbol}", assembly)
        self.assertNotIn("ptr", assembly)
        self.assertNotIn("%", assembly)

    def test_ir_harness_executes_on_linux(self):
        nasm, cc = self.run_toolchain()
        emitter = self.require_emitter()
        with tempfile.TemporaryDirectory(prefix="kairote-x86-ir-run-") as directory:
            work = Path(directory)
            asm = self.emit_ir_asm(work)
            asm_path = work / "Harness.asm"
            object_path = work / "Harness.o"
            driver_path = work / "Driver.c"
            binary_path = work / "Harness"
            assembled = subprocess.run(
                [nasm, "-f", "elf64", str(asm_path), "-o", str(object_path)],
                cwd=work, capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(assembled.returncode, 0, assembled.stdout + assembled.stderr + "\n" + asm)
            driver_path.write_text(IR_DRIVER)
            linked = subprocess.run(
                [cc, "-O1", str(driver_path), str(object_path), "-no-pie", "-o", str(binary_path)],
                cwd=work, capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(linked.returncode, 0, linked.stdout + linked.stderr)
            executed = subprocess.run([str(binary_path)], cwd=work, capture_output=True, timeout=5)
            self.assertEqual(executed.returncode, 0, f"IR harness exited with {executed.returncode}\n{asm}")

    def test_unsupported_ir_reports_errors_without_crashing(self):
        emitter = self.require_emitter()
        with tempfile.TemporaryDirectory(prefix="kairote-x86-ir-errors-") as directory:
            work = Path(directory)
            emitted = subprocess.run(
                [str(emitter), "errors", str(work / "Errors.asm")],
                cwd=work, capture_output=True, text=True, timeout=30,
            )
        self.assertEqual(emitted.returncode, 0, emitted.stdout + emitted.stderr)
        for message in (
            "SSA phi nodes are not supported",
            "ADDRESS_OF requires the KRO/native backend",
            "STACKALLOC requires the KRO/native backend",
            "128-bit pointer loads are not supported",
            "128-bit pointer stores are not supported",
            "128-bit array stores are not supported",
        ):
            self.assertIn(message, emitted.stderr)


if __name__ == "__main__":
    unittest.main()
