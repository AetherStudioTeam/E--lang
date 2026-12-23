"""ARM64 backend guards: malformed IR rejection, symbol prefixes, VAR resolution and heap context."""
import os
from pathlib import Path
import platform
import re
import struct
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
HARNESS_SOURCE = r"""
#include "Compiler/Backend/Kro/Arm64/Arm64Codegen.h"
#include "Compiler/Middle/Ir/Ir.h"
#include <pthread.h>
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

static void build_arg_oob(KrtIRBuilder* builder) {
    begin(builder, "f", 1, TOKEN_INT64, TOKEN_INT64, TOKEN_EOF);
    KrtIrReturn(builder, KrtIrArg(builder, 5));
}

static void build_params_null(KrtIRBuilder* builder) {
    KrtIRFunction* function = begin(builder, "f", 0, TOKEN_INT64, TOKEN_EOF, TOKEN_EOF);
    function->param_count = 1;
    function->params = NULL;
    KrtIrReturn(builder, KrtIrInteger(0, TOKEN_INT64));
}

static void build_bad_string_const(KrtIRBuilder* builder) {
    begin(builder, "f", 0, TOKEN_STRING, TOKEN_EOF, TOKEN_EOF);
    KrtIRValue value = KrtIrStringConst(builder, "hello");
    value.data.string_const_id = 99;
    KrtIrReturn(builder, value);
}

static void build_bad_value_type(KrtIRBuilder* builder) {
    begin(builder, "f", 0, TOKEN_INT32, TOKEN_EOF, TOKEN_EOF);
    KrtIrReturn(builder, KrtIrInteger(1, TOKEN_INT32));
    builder->current_block->last_inst->operands[0].type = KRT_IR_VALUE_COUNT;
}

static void build_temp_oob(KrtIRBuilder* builder) {
    begin(builder, "f", 0, TOKEN_INT32, TOKEN_EOF, TOKEN_EOF);
    KrtIrReturn(builder, KrtIrInteger(1, TOKEN_INT32));
    KrtIRValue* operand = &builder->current_block->last_inst->operands[0];
    operand->type = KRT_IR_VALUE_TEMP;
    operand->value_type = TOKEN_INT32;
    operand->data.index = 9000;
}

static void build_wide_imm(KrtIRBuilder* builder) {
    begin(builder, "f", 0, TOKEN_INT128, TOKEN_EOF, TOKEN_EOF);
    KrtIrReturn(builder, KrtIrInteger(1, TOKEN_INT128));
    KrtIRValue* operand = &builder->current_block->last_inst->operands[0];
    operand->type = KRT_IR_VALUE_IMM;
    operand->value_type = TOKEN_INT128;
    operand->data.imm = 5.0;
}

static void build_local_limit(KrtIRBuilder* builder) {
    begin(builder, "f", 0, TOKEN_INT32, TOKEN_EOF, TOKEN_EOF);
    for (int i = 0; i < 1025; i++) {
        char name[32];
        snprintf(name, sizeof(name), "v%d", i);
        KrtIrVarTypePush(builder, name, TOKEN_INT32, 0);
        KrtIrStore(builder, name, KrtIrInteger(i, TOKEN_INT32));
    }
    KrtIrReturn(builder, KrtIrInteger(0, TOKEN_INT32));
}

static void build_short_instruction(KrtIRBuilder* builder, KrtIROpcode opcode, int operand_count) {
    begin(builder, "f", 0, TOKEN_INT32, TOKEN_EOF, TOKEN_EOF);
    KrtIrNop(builder);
    KrtIRInst* inst = builder->current_block->last_inst;
    inst->opcode = opcode;
    inst->operand_count = operand_count;
    if (operand_count >= 1) {
        inst->operands[0] = KrtIrInteger(1, TOKEN_INT32);
    }
    KrtIrReturn(builder, KrtIrInteger(0, TOKEN_INT32));
}

static void build_null_func_name(KrtIRBuilder* builder) {
    KrtIRFunction* function = begin(builder, "f", 0, TOKEN_INT32, TOKEN_EOF, TOKEN_EOF);
    KrtIrReturn(builder, KrtIrInteger(0, TOKEN_INT32));
    function->name = NULL;
}

static void build_func_limit(KrtIRBuilder* builder) {
    for (int i = 0; i < 4097; i++) {
        char name[32];
        snprintf(name, sizeof(name), "f%d", i);
        KrtIrFunctionCreate(builder, name, NULL, 0, TOKEN_INT32);
    }
}

static void build_store_bad_result(KrtIRBuilder* builder) {
    begin(builder, "f", 0, TOKEN_INT32, TOKEN_EOF, TOKEN_EOF);
    KrtIrAdd(builder, KrtIrInteger(1, TOKEN_INT32), KrtIrInteger(2, TOKEN_INT32));
    KrtIRInst* add = builder->current_block->last_inst;
    add->result.type = KRT_IR_VALUE_VAR;
    add->result.data.name = NULL;
    add->result.value_type = TOKEN_INT32;
    KrtIrReturn(builder, KrtIrInteger(0, TOKEN_INT32));
}

static void build_prefix(KrtIRBuilder* builder) {
    begin(builder, "main", 0, TOKEN_INT32, TOKEN_EOF, TOKEN_EOF);
    KrtIrStringConst(builder, "hello");
    KrtIrReturn(builder, KrtIrInteger(0, TOKEN_INT32));
}

static void build_var_order(KrtIRBuilder* builder) {
    KrtIrModuleAddGlobal(builder, "value", TOKEN_INT64);
    begin(builder, "value", 0, TOKEN_INT64, TOKEN_EOF, TOKEN_EOF);
    KrtIrReturn(builder, KrtIrInteger(7, TOKEN_INT64));
    begin(builder, "reader", 0, TOKEN_INT64, TOKEN_EOF, TOKEN_EOF);
    KrtIrReturn(builder, KrtIrLoad(builder, "value"));
    begin(builder, "local_shadow", 0, TOKEN_INT64, TOKEN_EOF, TOKEN_EOF);
    KrtIrVarTypePush(builder, "later", TOKEN_INT64, 0);
    KrtIrStore(builder, "later", KrtIrInteger(42, TOKEN_INT64));
    KrtIrReturn(builder, KrtIrLoad(builder, "later"));
    begin(builder, "later", 0, TOKEN_INT64, TOKEN_EOF, TOKEN_EOF);
    KrtIrReturn(builder, KrtIrInteger(9, TOKEN_INT64));
}

typedef struct {
    const char* path;
    int result;
} StackJob;

static void* run_small_stack(void* argument) {
    StackJob* job = (StackJob*)argument;
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    if (!builder) {
        job->result = 2;
        return NULL;
    }
    begin(builder, "main", 0, TOKEN_INT32, TOKEN_EOF, TOKEN_EOF);
    KrtIrReturn(builder, KrtIrInteger(0, TOKEN_INT32));
    bool ok = KrtArm64Generate(NULL, job->path, builder->module);
    KrtIrBuilderDestroy(builder);
    job->result = ok ? 0 : 1;
    return NULL;
}

static int run_small_stack_scenario(const char* path) {
    pthread_attr_t attr;
    pthread_t thread;
    StackJob job = {.path = path, .result = 2};
    if (pthread_attr_init(&attr) != 0) {
        return 2;
    }
    if (pthread_attr_setstacksize(&attr, 128 * 1024) != 0) {
        pthread_attr_destroy(&attr);
        return 2;
    }
    int created = pthread_create(&thread, &attr, run_small_stack, &job);
    pthread_attr_destroy(&attr);
    if (created != 0) {
        return 2;
    }
    pthread_join(thread, NULL);
    return job.result;
}

int main(int argc, char** argv) {
    if (argc < 3) {
        return 2;
    }
    const char* path = argv[1];
    const char* scenario = argv[2];
    if (strcmp(scenario, "small_stack") == 0) {
        return run_small_stack_scenario(path);
    }
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    if (!builder) {
        return 2;
    }
    bool expect_ok = false;
    if (strcmp(scenario, "arg_oob") == 0) {
        build_arg_oob(builder);
    } else if (strcmp(scenario, "params_null") == 0) {
        build_params_null(builder);
    } else if (strcmp(scenario, "bad_string_const") == 0) {
        build_bad_string_const(builder);
    } else if (strcmp(scenario, "bad_value_type") == 0) {
        build_bad_value_type(builder);
    } else if (strcmp(scenario, "temp_oob") == 0) {
        build_temp_oob(builder);
    } else if (strcmp(scenario, "wide_imm") == 0) {
        build_wide_imm(builder);
    } else if (strcmp(scenario, "local_limit") == 0) {
        build_local_limit(builder);
    } else if (strcmp(scenario, "branch_short") == 0) {
        build_short_instruction(builder, KRT_IR_BRANCH, 0);
    } else if (strcmp(scenario, "address_of_short") == 0) {
        build_short_instruction(builder, KRT_IR_ADDRESS_OF, 0);
    } else if (strcmp(scenario, "address_of_bad") == 0) {
        build_short_instruction(builder, KRT_IR_ADDRESS_OF, 1);
    } else if (strcmp(scenario, "loadptr_short") == 0) {
        build_short_instruction(builder, KRT_IR_LOADPTR, 0);
    } else if (strcmp(scenario, "storeptr_short") == 0) {
        build_short_instruction(builder, KRT_IR_STOREPTR, 2);
    } else if (strcmp(scenario, "array_store_short") == 0) {
        build_short_instruction(builder, KRT_IR_ARRAY_STORE, 2);
    } else if (strcmp(scenario, "syscall_short") == 0) {
        build_short_instruction(builder, KRT_IR_SYSCALL, 0);
    } else if (strcmp(scenario, "pow_short") == 0) {
        build_short_instruction(builder, KRT_IR_POW, 1);
    } else if (strcmp(scenario, "store_bad_result") == 0) {
        build_store_bad_result(builder);
    } else if (strcmp(scenario, "null_func_name") == 0) {
        build_null_func_name(builder);
    } else if (strcmp(scenario, "func_limit") == 0) {
        build_func_limit(builder);
    } else if (strcmp(scenario, "prefix") == 0) {
        expect_ok = true;
        build_prefix(builder);
    } else if (strcmp(scenario, "var_order") == 0) {
        expect_ok = true;
        build_var_order(builder);
    } else {
        KrtIrBuilderDestroy(builder);
        return 2;
    }
    bool ok = KrtArm64Generate(NULL, path, builder->module);
    KrtIrBuilderDestroy(builder);
    return ok == expect_ok ? 0 : 1;
}
"""


def parse_kro(path):
    data = path.read_bytes()
    header = struct.unpack_from("<17I", data, 0)
    version, text_size, rodata_size, data_size = header[1], header[4], header[5], header[6]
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
    return {"arch": arch, "text": text, "symbols": symbols, "names": names, "relocs": relocs}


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


class Arm64CodegenGuards(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.directory = tempfile.TemporaryDirectory(prefix="kairote-arm64-guards-")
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

    def run_scenario(self, scenario, filename=None):
        output = self.path / (filename or f"{scenario}.kro")
        run = subprocess.run([str(self.harness), str(output), scenario], capture_output=True, text=True, timeout=60)
        return run, output

    def test_malformed_ir_is_rejected(self):
        scenarios = [
            "arg_oob", "params_null", "bad_string_const", "bad_value_type", "temp_oob", "wide_imm",
            "local_limit", "branch_short", "address_of_short", "address_of_bad", "loadptr_short",
            "storeptr_short", "array_store_short", "syscall_short", "pow_short", "store_bad_result",
            "null_func_name",
        ]
        for scenario in scenarios:
            with self.subTest(scenario=scenario):
                run, _ = self.run_scenario(scenario)
                self.assertEqual(run.returncode, 0, f"{scenario}: {run.stdout}{run.stderr}")
                self.assertIn("[KrtError]", run.stderr)

    def test_function_table_limit_is_reported(self):
        run, _ = self.run_scenario("func_limit")
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        self.assertIn("function table limit exceeded", run.stderr)

    def test_symbol_prefix_sanitizes_paths_and_special_characters(self):
        cases = [
            ("my+app@1.kro", "my_app_1_kro"),
            ("9app.kro", "_9app_kro"),
        ]
        if os.name != "nt":
            cases.append(("C:\\build dir\\1+app@x.kro", "_1_app_x_kro"))
        for filename, expected_prefix in cases:
            with self.subTest(filename=filename):
                run, output = self.run_scenario("prefix", filename)
                self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
                kro = parse_kro(output)
                self.assertEqual(kro["arch"], 0xAA64)
                for name in kro["names"].values():
                    self.assertRegex(name, r"^[A-Za-z_][A-Za-z0-9_]*$", f"invalid symbol name {name!r}")
                self.assertIn(expected_prefix + "str_const_0", kro["names"].values())

    def test_var_loads_global_value_regardless_of_function_order(self):
        run, output = self.run_scenario("var_order")
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        kro = parse_kro(output)
        bounds = function_table(kro)
        names = kro["names"]
        reader_words = words_of(kro, bounds, "reader")
        self.assertIn(0xF9400000, reader_words, "module global VAR must be dereferenced with ldr")
        reader_relocs = [names[reloc[1]] for reloc in relocs_in(kro, bounds, "reader")]
        self.assertIn("value", reader_relocs)
        shadow_relocs = [names[reloc[1]] for reloc in relocs_in(kro, bounds, "local_shadow")]
        self.assertNotIn("later", shadow_relocs, "local shadowing a later function must stay on the stack")
        shadow_words = words_of(kro, bounds, "local_shadow")
        self.assertTrue(any((word & 0xFFC003FF) == 0xF90003A0 for word in shadow_words))
        self.assertTrue(any((word & 0xFFC003FF) == 0xF94003A0 for word in shadow_words))

    def test_generation_succeeds_on_small_thread_stack(self):
        run, _ = self.run_scenario("small_stack")
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)


if __name__ == "__main__":
    unittest.main()
