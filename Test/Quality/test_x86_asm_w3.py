"""Regression coverage for the W3 x86-64 NASM backend low-severity fixes."""
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]


IR_EMITTER = r'''
#include "Compiler/Backend/Asm/X86/X86Codegen.h"
#include "Compiler/Backend/Asm/X86/X86RegAlloc.h"
#include "Compiler/Middle/Ir/Ir.h"
#include <limits.h>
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
        builder->temp_counter = 0;
    }
    return function;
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

static int generate_case(KrtIRBuilder* builder, const char* directory, const char* name) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s.asm", directory, name);
    int status = generate_to(builder, path);
    KrtIrBuilderDestroy(builder);
    return status;
}

static void replace_return_operand(KrtIRBuilder* builder, KrtIRValue value) {
    KrtIrReturn(builder, KrtIrImm(builder, 0));
    KrtIRInst* ret = KrtIrBlockGetLastInst(builder->current_block);
    if (ret && ret->operand_count >= 1) {
        ret->operands[0] = value;
    }
}

static int emit_warnings(const char* path) {
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    if (!builder) {
        return 2;
    }
    const char* names[1] = {"x"};
    const KrtTokenType types[1] = {TOKEN_INT64};
    begin_function(builder, "callee", 1, names, types, TOKEN_INT64);
    KrtIrReturn(builder, KrtIrArg(builder, 0));

    KrtIrModuleAddGlobal(builder, "g_callback", TOKEN_UINT64);

    begin_function(builder, "caller", 0, NULL, NULL, TOKEN_INT64);
    KrtIRValue arg = KrtIrImm(builder, 8);
    KrtIrCall(builder, "KrtMalloc", &arg, 1);
    KrtIrCall(builder, "KrtFree", &arg, 1);
    KrtIrCall(builder, "Console__WriteLine", &arg, 1);
    KrtIrCall(builder, "KrtLoadPtr", &arg, 1);
    KrtIrCall(builder, "callee", &arg, 1);
    KrtIrCall(builder, "g_callback", NULL, 0);
    KrtIrCall(builder, "mystery_symbol", NULL, 0);
    KrtIrReturn(builder, KrtIrImm(builder, 0));

    int status = generate_to(builder, path);
    KrtIrBuilderDestroy(builder);
    return status;
}

static int emit_errors(const char* directory) {
    int status = 0;
    {
        KrtIRBuilder* builder = KrtIrBuilderCreate();
        begin_function(builder, "f_str", 0, NULL, NULL, TOKEN_UINT64);
        KrtIRValue bad = {0};
        bad.type = KRT_IR_VALUE_STRING_CONST;
        bad.value_type = TOKEN_UINT64;
        bad.data.string_const_id = 99;
        replace_return_operand(builder, bad);
        status = generate_case(builder, directory, "str");
    }
    if (!status) {
        KrtIRBuilder* builder = KrtIrBuilderCreate();
        const char* names[1] = {"x"};
        const KrtTokenType types[1] = {TOKEN_INT64};
        begin_function(builder, "f_arg", 1, names, types, TOKEN_UINT64);
        KrtIRValue bad = {0};
        bad.type = KRT_IR_VALUE_ARG;
        bad.value_type = TOKEN_UINT64;
        bad.data.index = 5;
        replace_return_operand(builder, bad);
        status = generate_case(builder, directory, "arg");
    }
    if (!status) {
        KrtIRBuilder* builder = KrtIrBuilderCreate();
        begin_function(builder, "f_type", 0, NULL, NULL, TOKEN_UINT64);
        KrtIRValue bad = {0};
        bad.type = (KrtIRValueType)999;
        bad.value_type = TOKEN_UINT64;
        replace_return_operand(builder, bad);
        status = generate_case(builder, directory, "type");
    }
    if (!status) {
        KrtIRBuilder* builder = KrtIrBuilderCreate();
        begin_function(builder, "f_res", 0, NULL, NULL, TOKEN_UINT64);
        KrtIrAdd(builder, KrtIrImm(builder, 1), KrtIrImm(builder, 2));
        KrtIRInst* add = KrtIrBlockGetLastInst(builder->current_block);
        if (add) {
            add->result.type = (KrtIRValueType)999;
            add->result.value_type = TOKEN_INT64;
        }
        KrtIrReturn(builder, KrtIrImm(builder, 0));
        status = generate_case(builder, directory, "result");
    }
    if (!status) {
        KrtIRBuilder* builder = KrtIrBuilderCreate();
        begin_function(builder, "f_temp", 0, NULL, NULL, TOKEN_UINT64);
        KrtIRValue bad = {0};
        bad.type = KRT_IR_VALUE_TEMP;
        bad.value_type = TOKEN_UINT64;
        bad.data.index = -1;
        replace_return_operand(builder, bad);
        status = generate_case(builder, directory, "temp");
    }
    if (!status) {
        KrtIRBuilder* builder = KrtIrBuilderCreate();
        begin_function(builder, "f_func", 0, NULL, NULL, TOKEN_UINT64);
        KrtIRValue bad = {0};
        bad.type = KRT_IR_VALUE_FUNCTION;
        bad.value_type = TOKEN_UINT64;
        bad.data.function_name = NULL;
        replace_return_operand(builder, bad);
        status = generate_case(builder, directory, "func");
    }
    if (!status) {
        KrtIRBuilder* builder = KrtIrBuilderCreate();
        begin_function(builder, "f_var", 0, NULL, NULL, TOKEN_UINT64);
        KrtIRValue bad = {0};
        bad.type = KRT_IR_VALUE_VAR;
        bad.value_type = TOKEN_UINT64;
        bad.data.name = NULL;
        replace_return_operand(builder, bad);
        status = generate_case(builder, directory, "var");
    }
    if (!status) {
        KrtIRBuilder* builder = KrtIrBuilderCreate();
        begin_function(builder, "f_store_var", 0, NULL, NULL, TOKEN_UINT64);
        KrtIrAdd(builder, KrtIrImm(builder, 1), KrtIrImm(builder, 2));
        KrtIRInst* add = KrtIrBlockGetLastInst(builder->current_block);
        if (add) {
            add->result.type = KRT_IR_VALUE_VAR;
            add->result.value_type = TOKEN_INT64;
            add->result.data.name = NULL;
        }
        KrtIrReturn(builder, KrtIrImm(builder, 0));
        status = generate_case(builder, directory, "store_var");
    }
    if (!status) {
        KrtIRBuilder* builder = KrtIrBuilderCreate();
        begin_function(builder, "f_store_arg", 0, NULL, NULL, TOKEN_UINT64);
        KrtIrAdd(builder, KrtIrImm(builder, 1), KrtIrImm(builder, 2));
        KrtIRInst* add = KrtIrBlockGetLastInst(builder->current_block);
        if (add) {
            add->result.type = KRT_IR_VALUE_ARG;
            add->result.value_type = TOKEN_INT64;
            add->result.data.index = 9;
        }
        KrtIrReturn(builder, KrtIrImm(builder, 0));
        status = generate_case(builder, directory, "store_arg");
    }
    return status;
}

static int emit_tempnull_checks(const char* path) {
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    if (!builder) {
        return 2;
    }
    const char* names[1] = {"x"};
    const KrtTokenType types[1] = {TOKEN_INT64};
    KrtIRFunction* func = begin_function(builder, "temp_fn", 1, names, types, TOKEN_INT64);
    KrtIrReturn(builder, KrtIrArg(builder, 0));

    CodegenContext ctx;
    codegen_context_init(&ctx, func, builder->module);
    FILE* out = fopen(path, "w");
    if (!out) {
        codegen_context_destroy(&ctx);
        KrtIrBuilderDestroy(builder);
        return 2;
    }

    codegen_set_temp_in_register(&ctx, 0, NULL);
    TempLocation* loc = codegen_get_temp_location(&ctx, 0);
    printf("null_set_type=%d\n", loc ? (int)loc->type : -1);

    codegen_set_temp_in_register(&ctx, 0, "r10");
    loc = codegen_get_temp_location(&ctx, 0);
    printf("valid_set=%d:%s\n", loc ? (int)loc->type : -1, loc && loc->reg ? loc->reg : "none");

    if (loc) {
        loc->type = TEMP_LOC_REGISTER;
        loc->reg = NULL;
    }
    ctx.failed = 0;
    codegen_emit_load_temp(out, &ctx, 0, "rax");
    codegen_emit_store_temp(out, &ctx, 0, "rax");
    printf("null_reg_failed=%d\n", ctx.failed);

    ctx.failed = 0;
    codegen_emit_load_temp(NULL, NULL, 0, NULL);
    codegen_emit_store_temp(NULL, NULL, 0, NULL);
    printf("null_args_failed=%d\n", ctx.failed);

    ctx.failed = 0;
    codegen_emit_load_temp(out, &ctx, 99999, "rax");
    printf("bad_temp_failed=%d\n", ctx.failed);

    fclose(out);
    codegen_context_destroy(&ctx);
    KrtIrBuilderDestroy(builder);
    return 0;
}

static int emit_result_checks(const char* path) {
    int valid = 0;
    int invalid = 0;
    int null_output = 0;
    int null_module = 0;
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    if (!builder) {
        return 2;
    }
    begin_function(builder, "ok_fn", 0, NULL, NULL, TOKEN_INT64);
    KrtIrReturn(builder, KrtIrImm(builder, 0));
    FILE* output = fopen(path, "w");
    if (!output) {
        KrtIrBuilderDestroy(builder);
        return 2;
    }
    valid = KrtX86Generate(output, builder->module) ? 1 : 0;
    null_output = KrtX86Generate(NULL, builder->module) ? 1 : 0;
    null_module = KrtX86Generate(output, NULL) ? 1 : 0;
    fclose(output);
    KrtIrBuilderDestroy(builder);

    builder = KrtIrBuilderCreate();
    if (!builder) {
        return 2;
    }
    begin_function(builder, "bad_fn", 0, NULL, NULL, TOKEN_INT64);
    KrtIRValue bad = {0};
    bad.type = KRT_IR_VALUE_STRING_CONST;
    bad.value_type = TOKEN_INT64;
    bad.data.string_const_id = 99;
    replace_return_operand(builder, bad);
    output = fopen(path, "w");
    if (!output) {
        KrtIrBuilderDestroy(builder);
        return 2;
    }
    invalid = KrtX86Generate(output, builder->module) ? 1 : 0;
    fclose(output);
    KrtIrBuilderDestroy(builder);
    printf("valid=%d\n", valid);
    printf("invalid=%d\n", invalid);
    printf("null_output=%d\n", null_output);
    printf("null_module=%d\n", null_module);
    return 0;
}

static int emit_regalloc_checks(void) {
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    if (!builder) {
        return 2;
    }
    const char* names[1] = {"a"};
    const KrtTokenType types[1] = {TOKEN_INT64};
    KrtIRFunction* func = begin_function(builder, "ra_fn", 1, names, types, TOKEN_INT64);
    KrtIRValue a = KrtIrArg(builder, 0);
    KrtIRValue sum = KrtIrAdd(builder, a, KrtIrImm(builder, 1));
    KrtIrReturn(builder, sum);

    printf("create_null=%d\n", liveness_analysis_create(NULL) == NULL);
    printf("run_null=%d\n", liveness_analysis_run(NULL, NULL) == 0);

    LivenessAnalysis* analysis = liveness_analysis_create(func);
    printf("analysis_ok=%d\n", analysis != NULL);
    printf("run_ok=%d\n", liveness_analysis_run(analysis, func));

    analysis->inst_count = 0;
    printf("run_small=%d\n", liveness_analysis_run(analysis, func));

    ConflictGraph* graph = conflict_graph_create();
    conflict_graph_build(graph, analysis, func);
    printf("build_small_nodes=%d\n", graph->node_count);

    int before = graph->node_count;
    conflict_graph_add_edge(graph, -1, 5);
    conflict_graph_add_edge(graph, 5, 300);
    conflict_graph_add_edge(NULL, 0, 1);
    conflict_graph_build(NULL, NULL, NULL);
    printf("range_edges=%d\n", graph->node_count == before);
    printf("conflict_null=%d\n", conflict_graph_are_conflicting(NULL, 0, 1) == 0);
    printf("conflict_range=%d\n", conflict_graph_are_conflicting(graph, -1, 5) == 0);
    conflict_graph_destroy(graph);
    conflict_graph_destroy(NULL);

    printf("alloc_null_graph=%d\n", regalloc_allocate_with_capacity(NULL, 4, NULL) == NULL);
    ConflictGraph* empty = conflict_graph_create();
    RegAllocResult* zero = regalloc_allocate_with_capacity(empty, -1, analysis);
    printf("alloc_neg_cap=%d\n", zero != NULL && zero->capacity == 0);
    regalloc_result_destroy(zero);
    conflict_graph_destroy(empty);

    ConflictGraph* full = conflict_graph_create();
    for (int i = 0; i < X86_LIVESET_BITS; i++) {
        conflict_graph_add_edge(full, i, (i + 1) % X86_LIVESET_BITS);
    }
    printf("full_nodes=%d\n", full->node_count);
    printf("limit_warned=%d\n", full->limit_warned);
    conflict_graph_add_edge(full, 0, X86_LIVESET_BITS);
    printf("full_after_range=%d\n", full->node_count);
    conflict_graph_destroy(full);

    liveness_analysis_destroy(analysis);
    KrtIrBuilderDestroy(builder);

    builder = KrtIrBuilderCreate();
    if (!builder) {
        return 2;
    }
    func = begin_function(builder, "too_many_temps", 0, NULL, NULL, TOKEN_INT64);
    KrtIrAdd(builder, KrtIrImm(builder, 1), KrtIrImm(builder, 2));
    KrtIRInst* add = KrtIrBlockGetLastInst(builder->current_block);
    if (add) {
        add->result.data.index = X86_LIVESET_BITS;
    }
    KrtIrReturn(builder, KrtIrImm(builder, 0));
    RegAllocResult* too_many = x86_allocate_registers(func);
    printf("too_many=%d\n", too_many == NULL);
    if (too_many) {
        x86_regalloc_destroy(too_many);
    }
    KrtIrBuilderDestroy(builder);
    return 0;
}

static int emit_temp_capacity(void) {
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    if (!builder) {
        return 2;
    }
    const char* names[1] = {"a"};
    const KrtTokenType types[1] = {TOKEN_INT64};
    KrtIRFunction* func = begin_function(builder, "f_cap", 1, names, types, TOKEN_INT64);
    KrtIRValue a = KrtIrArg(builder, 0);
    KrtIRValue sum = KrtIrAdd(builder, a, KrtIrImm(builder, 1));
    KrtIRInst* add = KrtIrBlockGetLastInst(builder->current_block);
    if (add) {
        add->result.data.index = X86_TEMP_INITIAL_CAPACITY - 1;
    }
    KrtIrReturn(builder, sum);
    CodegenContext ctx;
    codegen_context_init(&ctx, func, builder->module);
    printf("capacity=%d\n", ctx.temp_locations.capacity);
    printf("failed=%d\n", ctx.failed);
    codegen_context_destroy(&ctx);
    KrtIrBuilderDestroy(builder);
    return 0;
}

static int emit_temp_limit(const char* path) {
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    if (!builder) {
        return 2;
    }
    begin_function(builder, "f_temp_limit", 0, NULL, NULL, TOKEN_INT64);
    KrtIrAdd(builder, KrtIrImm(builder, 1), KrtIrImm(builder, 2));
    KrtIRInst* add = KrtIrBlockGetLastInst(builder->current_block);
    if (add) {
        add->result.data.index = INT_MAX - 1;
    }
    KrtIrReturn(builder, KrtIrImm(builder, 0));
    int status = generate_to(builder, path);
    KrtIrBuilderDestroy(builder);
    return status;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        return 64;
    }
    if (strcmp(argv[1], "regalloc") == 0) {
        return emit_regalloc_checks();
    }
    if (strcmp(argv[1], "temp_capacity") == 0) {
        return emit_temp_capacity();
    }
    if (strcmp(argv[1], "temp_limit") == 0) {
        if (argc < 3) {
            return 64;
        }
        return emit_temp_limit(argv[2]);
    }
    if (argc < 3) {
        return 64;
    }
    if (strcmp(argv[1], "warnings") == 0) {
        return emit_warnings(argv[2]);
    }
    if (strcmp(argv[1], "errors") == 0) {
        return emit_errors(argv[2]);
    }
    if (strcmp(argv[1], "tempnull") == 0) {
        return emit_tempnull_checks(argv[2]);
    }
    if (strcmp(argv[1], "result") == 0) {
        return emit_result_checks(argv[2]);
    }
    return 64;
}
'''


class X86AsmW3Backend(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.ir_temp = tempfile.TemporaryDirectory(prefix="kairote-x86-w3-")
        cls.emitter = cls.build_emitter(Path(cls.ir_temp.name))

    @classmethod
    def tearDownClass(cls):
        cls.ir_temp.cleanup()

    @classmethod
    def build_emitter(cls, directory):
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

    def run_emitter(self, mode, path=None):
        emitter = self.require_emitter()
        args = [str(emitter), mode]
        if path is not None:
            args.append(str(path))
        result = subprocess.run(args, capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return result

    def test_known_symbols_do_not_warn(self):
        with tempfile.TemporaryDirectory(prefix="kairote-x86-w3-warn-") as directory:
            asm_path = Path(directory) / "Warnings.asm"
            result = self.run_emitter("warnings", asm_path)
            assembly = asm_path.read_text()
        warnings = [line for line in result.stderr.splitlines() if "unknown symbol" in line]
        self.assertEqual(len(warnings), 1, result.stderr)
        self.assertIn("mystery_symbol", warnings[0])
        for known in ("KrtMalloc", "KrtFree", "Console__WriteLine", "KrtLoadPtr", "callee", "g_callback"):
            self.assertNotIn(known, warnings[0])
        self.assertIn("extern KrtMalloc", assembly)
        self.assertIn("extern KrtLoadPtr", assembly)
        self.assertIn("call KrtMalloc", assembly)
        self.assertIn("call KrtLoadPtr", assembly)
        self.assertIn("call g_callback", assembly)
        self.assertIn("call mystery_symbol", assembly)
        self.assertIn("extern mystery_symbol", assembly)
        self.assertNotIn("extern g_callback", assembly)

    def test_invalid_values_report_errors(self):
        with tempfile.TemporaryDirectory(prefix="kairote-x86-w3-errors-") as directory:
            result = self.run_emitter("errors", directory)
            str_asm = (Path(directory) / "str.asm").read_text()
        for message in (
            "invalid string constant id 99",
            "invalid argument index 5",
            "cannot load IR value type 999",
            "cannot store IR result type 999",
            "invalid temporary index -1",
            "function value has no symbol name",
            "variable value has no name",
            "variable result has no name",
            "invalid argument result index 9",
        ):
            self.assertIn(message, result.stderr)
        self.assertNotIn("string_const_99", str_asm)

    def test_generate_reports_failure(self):
        with tempfile.TemporaryDirectory(prefix="kairote-x86-w4-result-") as directory:
            asm_path = Path(directory) / "Result.asm"
            result = self.run_emitter("result", asm_path)
        values = dict(re.findall(r"^(\w+)=(\S+)$", result.stdout, re.M))
        self.assertEqual(values.get("valid"), "1")
        self.assertEqual(values.get("invalid"), "0")
        self.assertEqual(values.get("null_output"), "0")
        self.assertEqual(values.get("null_module"), "0")
        self.assertIn("invalid string constant id 99", result.stderr)

    def test_null_register_name_is_rejected(self):
        with tempfile.TemporaryDirectory(prefix="kairote-x86-w3-null-") as directory:
            asm_path = Path(directory) / "Null.asm"
            result = self.run_emitter("tempnull", asm_path)
        values = dict(re.findall(r"^(\w+)=(\S+)$", result.stdout, re.M))
        self.assertEqual(values.get("null_set_type"), "0")
        self.assertEqual(values.get("valid_set"), "1:r10")
        self.assertEqual(values.get("null_reg_failed"), "1")
        self.assertEqual(values.get("null_args_failed"), "0")
        self.assertEqual(values.get("bad_temp_failed"), "1")
        self.assertEqual(result.stderr.count("temporary 0 has no register name"), 2, result.stderr)
        self.assertIn("invalid temporary index 99999", result.stderr)

    def test_regalloc_defensive_checks(self):
        result = self.run_emitter("regalloc")
        values = dict(re.findall(r"^(\w+)=(\S+)$", result.stdout, re.M))
        self.assertEqual(values.get("create_null"), "1")
        self.assertEqual(values.get("run_null"), "1")
        self.assertEqual(values.get("analysis_ok"), "1")
        self.assertEqual(values.get("run_ok"), "1")
        self.assertEqual(values.get("run_small"), "0")
        self.assertGreaterEqual(int(values.get("build_small_nodes", "0")), 1)
        self.assertEqual(values.get("range_edges"), "1")
        self.assertEqual(values.get("conflict_null"), "1")
        self.assertEqual(values.get("conflict_range"), "1")
        self.assertEqual(values.get("alloc_null_graph"), "1")
        self.assertEqual(values.get("alloc_neg_cap"), "1")
        self.assertEqual(values.get("full_nodes"), "256")
        self.assertEqual(values.get("limit_warned"), "0")
        self.assertEqual(values.get("full_after_range"), "256")
        self.assertEqual(values.get("too_many"), "1")
        self.assertIn("supports at most 256 temporaries", result.stderr)

    def test_temp_array_capacity_boundary_and_overflow(self):
        result = self.run_emitter("temp_capacity")
        values = dict(re.findall(r"^(\w+)=(\S+)$", result.stdout, re.M))
        self.assertEqual(values.get("capacity"), str(256))
        self.assertEqual(values.get("failed"), "0")
        with tempfile.TemporaryDirectory(prefix="kairote-x86-w3-tempmax-") as directory:
            asm_path = Path(directory) / "TempMax.asm"
            limit = self.run_emitter("temp_limit", asm_path)
        self.assertIn("X86 temp array capacity overflow", limit.stderr)


if __name__ == "__main__":
    unittest.main()
