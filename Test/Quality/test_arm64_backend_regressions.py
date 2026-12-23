"""ARM64 lowering regressions: entry selection, local slots, POW and wide frames."""
import os
from pathlib import Path
import platform
import struct
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
HARNESS_SOURCE = r"""
#include "Compiler/Backend/Kro/Arm64/Arm64Codegen.h"
#include "Compiler/Middle/Ir/Ir.h"
#include <stdio.h>
#include <string.h>

static KrtIRFunction* begin(KrtIRBuilder* builder, const char* name, int param_count, KrtTokenType ret,
                            KrtTokenType p0, KrtTokenType p1) {
    KrtIRParam params[2] = {
        {.name = "a", .type = p0, .is_params = 0, .is_array = false},
        {.name = "b", .type = p1, .is_params = 0, .is_array = false},
    };
    KrtIRFunction* function = KrtIrFunctionCreate(builder, name, param_count ? params : NULL, param_count, ret);
    KrtIrFunctionSetEntry(builder, function);
    return function;
}

static void build_entries(KrtIRBuilder* builder) {
    begin(builder, "_KrtMainEntry", 0, TOKEN_INT32, TOKEN_EOF, TOKEN_EOF);
    KrtIrReturn(builder, KrtIrInteger(11, TOKEN_INT32));
    begin(builder, "main", 0, TOKEN_INT32, TOKEN_EOF, TOKEN_EOF);
    KrtIrReturn(builder, KrtIrInteger(22, TOKEN_INT32));
    begin(builder, "_ZN4MainEv", 0, TOKEN_INT32, TOKEN_EOF, TOKEN_EOF);
    KrtIrReturn(builder, KrtIrInteger(33, TOKEN_INT32));
}

static void build_entry_main(KrtIRBuilder* builder) {
    begin(builder, "main", 0, TOKEN_INT32, TOKEN_EOF, TOKEN_EOF);
    KrtIrReturn(builder, KrtIrInteger(22, TOKEN_INT32));
    begin(builder, "_ZN4MainEv", 0, TOKEN_INT32, TOKEN_EOF, TOKEN_EOF);
    KrtIrReturn(builder, KrtIrInteger(33, TOKEN_INT32));
}

static void build_entry_mangled(KrtIRBuilder* builder) {
    begin(builder, "_ZN4MainEv", 0, TOKEN_INT32, TOKEN_EOF, TOKEN_EOF);
    KrtIrReturn(builder, KrtIrInteger(33, TOKEN_INT32));
}

static void build_shadow(KrtIRBuilder* builder) {
    begin(builder, "helper", 0, TOKEN_INT64, TOKEN_EOF, TOKEN_EOF);
    KrtIrReturn(builder, KrtIrInteger(7, TOKEN_INT64));

    begin(builder, "caller", 0, TOKEN_INT64, TOKEN_EOF, TOKEN_EOF);
    KrtIrVarTypePush(builder, "helper", TOKEN_INT64, 0);
    KrtIrStore(builder, "helper", KrtIrInteger(42, TOKEN_INT64));
    KrtIrReturn(builder, KrtIrLoad(builder, "helper"));

    begin(builder, "external_user", 0, TOKEN_INT64, TOKEN_EOF, TOKEN_EOF);
    KrtIrVarTypePush(builder, "extlib", TOKEN_INT64, 0);
    KrtIrStore(builder, "extlib", KrtIrInteger(5, TOKEN_INT64));
    KrtIrCall(builder, "extlib", NULL, 0);
    KrtIrReturn(builder, KrtIrLoad(builder, "extlib"));

    KrtIrModuleAddGlobal(builder, "counter", TOKEN_INT64);
    begin(builder, "read_global", 0, TOKEN_INT64, TOKEN_EOF, TOKEN_EOF);
    KrtIrReturn(builder, KrtIrLoad(builder, "counter"));
}

static KrtIRValue pow_value(KrtIRBuilder* builder, KrtIRValue lhs, KrtIRValue rhs) {
    KrtIRValue result = KrtIrAdd(builder, lhs, rhs);
    if (builder && builder->current_block && builder->current_block->last_inst) {
        builder->current_block->last_inst->opcode = KRT_IR_POW;
    }
    return result;
}

static void build_pow(KrtIRBuilder* builder) {
    begin(builder, "pow64", 2, TOKEN_INT64, TOKEN_INT64, TOKEN_INT32);
    KrtIrReturn(builder, pow_value(builder, KrtIrArg(builder, 0), KrtIrArg(builder, 1)));
    begin(builder, "pow64_narrow_base", 2, TOKEN_INT64, TOKEN_INT32, TOKEN_INT64);
    KrtIrReturn(builder, pow_value(builder, KrtIrArg(builder, 0), KrtIrArg(builder, 1)));
    begin(builder, "pow32", 2, TOKEN_INT32, TOKEN_INT32, TOKEN_INT32);
    KrtIrReturn(builder, pow_value(builder, KrtIrArg(builder, 0), KrtIrArg(builder, 1)));
    begin(builder, "pow128", 2, TOKEN_INT128, TOKEN_INT128, TOKEN_INT128);
    KrtIrReturn(builder, pow_value(builder, KrtIrArg(builder, 0), KrtIrArg(builder, 1)));
}

static void build_widths(KrtIRBuilder* builder) {
    begin(builder, "temp_mix", 2, TOKEN_INT128, TOKEN_INT32, TOKEN_INT128);
    KrtIRValue t = KrtIrAdd(builder, KrtIrArg(builder, 0), KrtIrInteger(1, TOKEN_INT32));
    KrtIrAdd(builder, KrtIrArg(builder, 0), KrtIrInteger(2, TOKEN_INT32));
    KrtIRValue wide_t = KrtIrTyped(builder, t, TOKEN_INT128);
    KrtIrReturn(builder, KrtIrAdd(builder, wide_t, KrtIrArg(builder, 1)));

    begin(builder, "local_mix", 2, TOKEN_INT128, TOKEN_INT32, TOKEN_INT128);
    KrtIrVarTypePush(builder, "x", TOKEN_INT32, 0);
    KrtIrStore(builder, "x", KrtIrArg(builder, 0));
    KrtIRValue lx = KrtIrTyped(builder, KrtIrLoad(builder, "x"), TOKEN_INT128);
    KrtIrReturn(builder, KrtIrAdd(builder, lx, KrtIrArg(builder, 1)));
}

int main(int argc, char** argv) {
    if (argc < 3) {
        return 2;
    }
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    if (!builder) {
        return 2;
    }
    if (strcmp(argv[2], "entries") == 0) {
        build_entries(builder);
    } else if (strcmp(argv[2], "entry_main") == 0) {
        build_entry_main(builder);
    } else if (strcmp(argv[2], "entry_mangled") == 0) {
        build_entry_mangled(builder);
    } else if (strcmp(argv[2], "shadow") == 0) {
        build_shadow(builder);
    } else if (strcmp(argv[2], "pow") == 0) {
        build_pow(builder);
    } else if (strcmp(argv[2], "widths") == 0) {
        build_widths(builder);
    } else {
        KrtIrBuilderDestroy(builder);
        return 2;
    }
    bool ok = KrtArm64Generate(NULL, argv[1], builder->module);
    KrtIrBuilderDestroy(builder);
    return ok ? 0 : 1;
}
"""

RUNNER_SOURCE = r"""
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#ifndef MAP_ANONYMOUS
#define MAP_ANONYMOUS MAP_ANON
#endif

typedef unsigned long long u64;
typedef unsigned __int128 u128;

int main(int argc, char** argv) {
    if (argc < 4) {
        return 2;
    }
    const char* kind = argv[1];
    const char* path = argv[2];
    FILE* file = fopen(path, "rb");
    if (!file) {
        return 2;
    }
    fseek(file, 0, SEEK_END);
    long length = ftell(file);
    fseek(file, 0, SEEK_SET);
    unsigned char* code = (unsigned char*)malloc((size_t)length + 16);
    if (!code || fread(code, 1, (size_t)length, file) != (size_t)length) {
        return 2;
    }
    fclose(file);
    size_t mapped = ((size_t)length + 4095u) & ~(size_t)4095u;
    void* memory = mmap(NULL, mapped, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED) {
        return 2;
    }
    memcpy(memory, code, (size_t)length);
    if (mprotect(memory, mapped, PROT_READ | PROT_EXEC) != 0) {
        return 2;
    }
    if (strcmp(kind, "pow64") == 0 || strcmp(kind, "pow32") == 0) {
        u64 (*fn)(u64, u64) = (u64 (*)(u64, u64))memory;
        u64 a = strtoull(argv[3], NULL, 0);
        u64 b = strtoull(argv[4], NULL, 0);
        printf("%llu\n", (unsigned long long)fn(a, b));
    } else if (strcmp(kind, "pow128") == 0) {
        u128 (*fn)(u128, u128) = (u128 (*)(u128, u128))memory;
        unsigned long long alo = strtoull(argv[3], NULL, 0);
        unsigned long long ahi = strtoull(argv[4], NULL, 0);
        unsigned long long blo = strtoull(argv[5], NULL, 0);
        unsigned long long bhi = strtoull(argv[6], NULL, 0);
        u128 result = fn((u128)alo | ((u128)ahi << 64), (u128)blo | ((u128)bhi << 64));
        printf("%llu %llu\n", (unsigned long long)(u64)result, (unsigned long long)(u64)(result >> 64));
    }
    return 0;
}
"""


def parse_kro(path):
    data = path.read_bytes()
    header = struct.unpack_from("<17I", data, 0)
    version, entry, text_size, rodata_size, data_size = header[1], header[3], header[4], header[5], header[6]
    sym_count, strtab_size, reloc_count, arch = header[13], header[14], header[15], header[16]
    if version != 2:
        raise AssertionError(f"unexpected KRO version {version}")
    offset = 68
    text = data[offset:offset + text_size]
    offset += text_size + rodata_size + data_size
    symbols = [struct.unpack_from("<8I", data, offset + i * 32) for i in range(sym_count)]
    offset += sym_count * 32
    relocs = [struct.unpack_from("<4I", data, offset + i * 16) for i in range(reloc_count)]
    offset += reloc_count * 16
    strings = data[offset:offset + strtab_size]

    def name_at(index):
        end = strings.find(b"\0", index)
        return strings[index:end].decode()

    names = {index: name_at(symbol[0]) for index, symbol in enumerate(symbols)}
    return {
        "arch": arch,
        "entry": entry,
        "text": text,
        "symbols": symbols,
        "names": names,
        "relocs": relocs,
    }


def function_table(kro):
    entries = []
    for index, symbol in enumerate(kro["symbols"]):
        if symbol[3] == 1 and symbol[5] == 1:
            entries.append((symbol[1], kro["names"][index]))
    entries.sort()
    bounds = {}
    for position, (start, name) in enumerate(entries):
        end = entries[position + 1][0] if position + 1 < len(entries) else len(kro["text"])
        bounds[name] = (start, end)
    return bounds


def words_of(kro, bounds, name):
    start, end = bounds[name]
    return [struct.unpack_from("<I", kro["text"], position)[0] for position in range(start, end, 4)]


def relocs_in(kro, bounds, name):
    start, end = bounds[name]
    return [reloc for reloc in kro["relocs"] if start <= reloc[0] < end]


def bl_target(insn, pc):
    delta = insn & 0x03FFFFFF
    if delta & 0x02000000:
        delta -= 0x04000000
    return pc + delta * 4


class Arm64BackendRegressions(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.directory = tempfile.TemporaryDirectory(prefix="kairote-arm64-regressions-")
        cls.path = Path(cls.directory.name)
        harness = cls.path / "harness"
        source = cls.path / "harness.c"
        source.write_text(HARNESS_SOURCE)
        prefix = ROOT / "Re.KrtC/src"
        sources = [
            prefix / "Compiler/Backend/Kro/Arm64/Arm64Codegen.c",
            prefix / "Tools/KroWriter.c",
            prefix / "Compiler/Middle/Ir/Ir.c",
            prefix / "Compiler/Middle/Ir/IrMemory.c",
            prefix / "Compiler/Frontend/Lexer/Tokenizer.c",
            prefix / "Compiler/Frontend/Semantic/SymbolTable.c",
            prefix / "Compiler/Frontend/Semantic/NameMangling.c",
            prefix / "Core/Memory/Allocator.c",
            prefix / "Core/Memory/Arena.c",
            prefix / "Core/Utils/KrtString.c",
            prefix / "Accelerator.c",
        ]
        command = [os.environ.get("CC", "cc"), "-std=gnu11", "-O1",
                   "-I" + str(prefix), "-I" + str(prefix / "Core"), "-I" + str(prefix / "Tools"),
                   str(source), *[str(item) for item in sources], "-lm", "-lpthread", "-o", str(harness)]
        build = subprocess.run(command, capture_output=True, text=True, timeout=180)
        if build.returncode != 0:
            raise AssertionError(build.stdout + build.stderr)
        cls.harness = harness

    @classmethod
    def tearDownClass(cls):
        cls.directory.cleanup()

    def compile_scenario(self, scenario):
        output = self.path / f"{scenario}.kro"
        run = subprocess.run([str(self.harness), str(output), scenario], capture_output=True, text=True, timeout=30)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        return parse_kro(output)

    def compile_runner(self):
        runner = self.path / "runner"
        if not runner.exists():
            source = self.path / "runner.c"
            source.write_text(RUNNER_SOURCE)
            build = subprocess.run([os.environ.get("CC", "cc"), "-O1", str(source), "-o", str(runner)],
                                   capture_output=True, text=True, timeout=120)
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
        return runner

    def run_arm64(self, kro, bounds, name, arguments):
        start, end = bounds[name]
        code_path = self.path / f"{name}.bin"
        code_path.write_bytes(kro["text"][start:end])
        runner = self.compile_runner()
        result = subprocess.run([str(runner), arguments[0], str(code_path), *arguments[1:]],
                                capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return result.stdout.strip()

    def test_start_reads_argc_argv_and_calls_highest_precedence_entry(self):
        kro = self.compile_scenario("entries")
        self.assertEqual(kro["arch"], 0xAA64)
        bounds = function_table(kro)
        self.assertIn("_start", bounds)
        start = bounds["_start"][0]
        self.assertEqual(kro["entry"], start)
        words = words_of(kro, bounds, "_start")
        self.assertGreaterEqual(len(words), 5)
        self.assertEqual(words[0], 0xF94003E0, "_start must load argc from [sp]")
        self.assertEqual(words[1], 0x910023E1, "_start must compute argv = sp + 8")
        self.assertEqual(words[2] & 0xFC000000, 0x94000000, "_start must branch with link")
        self.assertEqual(bl_target(words[2], start + 8), bounds["_KrtMainEntry"][0],
                         "_KrtMainEntry must win over main and _ZN4MainEv")
        self.assertEqual(words[3], 0xD2800BA8, "exit syscall number 93 must be loaded")
        self.assertEqual(words[4], 0xD4000001, "svc #0 must terminate _start")

    def test_entry_precedence_prefers_main_over_mangled(self):
        kro = self.compile_scenario("entry_main")
        bounds = function_table(kro)
        self.assertIn("_start", bounds)
        start = bounds["_start"][0]
        words = words_of(kro, bounds, "_start")
        self.assertEqual(bl_target(words[2], start + 8), bounds["main"][0],
                         "main must win over _ZN4MainEv regardless of function order")

    def test_mangled_main_entry_generates_start(self):
        kro = self.compile_scenario("entry_mangled")
        bounds = function_table(kro)
        self.assertIn("_start", bounds)
        self.assertEqual(kro["entry"], bounds["_start"][0])
        start = bounds["_start"][0]
        words = words_of(kro, bounds, "_start")
        self.assertEqual(bl_target(words[2], start + 8), bounds["_ZN4MainEv"][0])

    def test_local_with_function_name_uses_stack_slot(self):
        kro = self.compile_scenario("shadow")
        bounds = function_table(kro)
        names = kro["names"]
        caller_relocs = [names[reloc[1]] for reloc in relocs_in(kro, bounds, "caller")]
        self.assertNotIn("helper", caller_relocs,
                         "local shadowing a module function must not access the function symbol")
        words = words_of(kro, bounds, "caller")
        self.assertTrue(any((word & 0xFFC003FF) == 0xF90003A0 for word in words),
                        "local store must write an x29 stack slot")
        self.assertTrue(any((word & 0xFFC003FF) == 0xF94003A0 for word in words),
                        "local load must read an x29 stack slot")

    def test_local_with_external_symbol_added_later_stays_on_stack(self):
        kro = self.compile_scenario("shadow")
        bounds = function_table(kro)
        names = kro["names"]
        relocs = relocs_in(kro, bounds, "external_user")
        external_relocs = [reloc for reloc in relocs if names[reloc[1]] == "extlib"]
        self.assertEqual(len(external_relocs), 1, "only the call may reference the external symbol")
        self.assertEqual(external_relocs[0][2], 0x43, "the call must use CALL26 relocation")
        words = words_of(kro, bounds, "external_user")
        stores = [word for word in words if (word & 0xFFC003FF) == 0xF90003A0]
        loads = [word for word in words if (word & 0xFFC003FF) == 0xF94003A0]
        self.assertTrue(stores and loads, "local accesses must stay on the stack after the call")

    def test_module_global_still_uses_symbol_address(self):
        kro = self.compile_scenario("shadow")
        bounds = function_table(kro)
        names = kro["names"]
        reloc_names = [names[reloc[1]] for reloc in relocs_in(kro, bounds, "read_global")]
        self.assertIn("counter", reloc_names)
        words = words_of(kro, bounds, "read_global")
        self.assertTrue(any((word & 0xFFC00000) == 0xF9400000 for word in words),
                        "global read must load through the symbol address")

    def test_pow_width_follows_result_type_and_uses_fast_exponentiation(self):
        kro = self.compile_scenario("pow")
        bounds = function_table(kro)
        pow64 = words_of(kro, bounds, "pow64")
        self.assertIn(0x9B007C84, pow64, "int64 POW must multiply the accumulator with 64-bit MUL")
        self.assertIn(0x9B007C00, pow64, "int64 POW must square the base with 64-bit MUL")
        self.assertTrue(any((word & 0xFFF8001F) == 0x36000002 for word in pow64),
                        "fast exponentiation must test the low exponent bit")
        self.assertIn(0x93C30443, pow64, "fast exponentiation must shift the exponent pair")
        self.assertIn(0xD341FC42, pow64, "fast exponentiation must shift the low exponent word")
        self.assertTrue(any((word & 0xFF00001F) == 0x5400000B for word in pow64),
                        "signed exponent must branch out when <= 0")
        narrow_base = words_of(kro, bounds, "pow64_narrow_base")
        self.assertIn(0x9B007C84, narrow_base,
                      "int64 result with int32 base must use the result width, not the base width")
        self.assertNotIn(0x1B007C84, narrow_base)
        pow32 = words_of(kro, bounds, "pow32")
        self.assertIn(0x1B007C84, pow32, "int32 POW must use 32-bit MUL")
        self.assertIn(0x1B007C00, pow32)
        pow128 = words_of(kro, bounds, "pow128")
        self.assertIn(0x9BC07C87, pow128, "int128 POW must use UMULH for the high word")
        self.assertIn(0xAA0503E1, pow128, "int128 POW must move the high word into x1")

    def test_temp_and_local_slots_reserve_maximum_width(self):
        kro = self.compile_scenario("widths")
        bounds = function_table(kro)
        for name in ("temp_mix", "local_mix"):
            start = bounds[name][0]
            first = struct.unpack_from("<I", kro["text"], start)[0]
            self.assertEqual(first & 0xFFC003FF, 0xD10003FF, f"{name} must start with sub sp, sp, #imm")
            frame_bytes = ((first >> 10) & 0xFFF) + 16
            # Two arguments (1 + 2 slots), one wide 16-byte slot, one wide result pair and the return temp.
            expected = 96 if name == "temp_mix" else 80
            self.assertEqual(frame_bytes, expected, f"{name} must reserve 16 bytes for the widened slot")
            words = words_of(kro, bounds, name)
            high_loads = [(((word >> 10) & 0xFFF) * 8) for word in words
                          if (word & 0xFFC003FF) == 0xF94003A1]
            self.assertIn(48, high_loads, f"{name} must read the high word from the second slot")

    @unittest.skipUnless(platform.machine() in ("arm64", "aarch64"), "native AArch64 execution required")
    def test_pow_runtime_semantics(self):
        kro = self.compile_scenario("pow")
        bounds = function_table(kro)
        self.assertEqual(self.run_arm64(kro, bounds, "pow64", ["pow64", "3", "5"]), "243")
        self.assertEqual(self.run_arm64(kro, bounds, "pow64", ["pow64", "2", "0"]), "1")
        self.assertEqual(self.run_arm64(kro, bounds, "pow64", ["pow64", "2", "18446744073709551615"]), "1")
        self.assertEqual(self.run_arm64(kro, bounds, "pow64", ["pow64", "-2", "3"]),
                         str((1 << 64) - 8))
        self.assertEqual(self.run_arm64(kro, bounds, "pow64", ["pow64", "2", "40"]), "1099511627776")
        self.assertEqual(self.run_arm64(kro, bounds, "pow64_narrow_base", ["pow64", "2", "40"]),
                         "1099511627776")
        self.assertEqual(self.run_arm64(kro, bounds, "pow32", ["pow32", "3", "5"]), "243")
        self.assertEqual(self.run_arm64(kro, bounds, "pow32", ["pow32", "-3", "3"]),
                         str((1 << 64) - 27))
        self.assertEqual(self.run_arm64(kro, bounds, "pow128", ["pow128", "3", "0", "5", "0"]), "243 0")
        self.assertEqual(self.run_arm64(kro, bounds, "pow128", ["pow128", "2", "0", "100", "0"]),
                         f"{(1 << 100) & ((1 << 64) - 1)} {((1 << 100) >> 64)}")
        self.assertEqual(self.run_arm64(kro, bounds, "pow128", ["pow128", "3", "1", "2", "0"]), "9 6")
        self.assertEqual(self.run_arm64(kro, bounds, "pow128", ["pow128", "2", "0", "18446744073709551615",
                                                                "18446744073709551615"]), "1 0")
        self.assertEqual(self.run_arm64(kro, bounds, "pow128", ["pow128", "1", "0", "18446744073709551615",
                                                                "1"]), "1 0")


if __name__ == "__main__":
    unittest.main()
