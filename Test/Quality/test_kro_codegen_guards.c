#include "Compiler/Backend/Kro/X86/KroCodegen.c"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static KrtIRFunction* begin(KrtIRBuilder* builder, const char* name, int param_count, KrtTokenType ret, KrtTokenType p0,
                            KrtTokenType p1) {
    KrtIRParam params[2] = {
        {.name = "a", .type = p0, .is_params = 0, .is_array = false},
        {.name = "b", .type = p1, .is_params = 0, .is_array = false},
    };
    KrtIRFunction* function = KrtIrFunctionCreate(builder, name, param_count ? params : NULL, param_count, ret);
    KrtIrFunctionSetEntry(builder, function);
    return function;
}

static void build_address_of_no_operands(KrtIRBuilder* builder) {
    begin(builder, "f", 1, TOKEN_INT64, TOKEN_INT64, TOKEN_EOF);
    KrtIrNop(builder);
    KrtIRInst* inst = builder->current_block->last_inst;
    inst->opcode = KRT_IR_ADDRESS_OF;
    inst->operand_count = 0;
    KrtIrReturn(builder, KrtIrInteger(0, TOKEN_INT64));
}

static void build_address_of_bad_storage(KrtIRBuilder* builder) {
    begin(builder, "f", 1, TOKEN_INT64, TOKEN_INT64, TOKEN_EOF);
    KrtIrNop(builder);
    KrtIRInst* inst = builder->current_block->last_inst;
    inst->opcode = KRT_IR_ADDRESS_OF;
    inst->operand_count = 1;
    inst->operands[0] = KrtIrInteger(1, TOKEN_INT64);
    KrtIrReturn(builder, KrtIrInteger(0, TOKEN_INT64));
}

static void build_address_of_arg_oob(KrtIRBuilder* builder) {
    begin(builder, "f", 1, TOKEN_INT64, TOKEN_INT64, TOKEN_EOF);
    KrtIrAddressOf(builder, KrtIrArg(builder, 5));
    KrtIrReturn(builder, KrtIrInteger(0, TOKEN_INT64));
}

static void build_address_of_null_var(KrtIRBuilder* builder) {
    begin(builder, "f", 0, TOKEN_INT64, TOKEN_EOF, TOKEN_EOF);
    KrtIrAddressOf(builder, KrtIrVar(builder, NULL));
    KrtIrReturn(builder, KrtIrInteger(0, TOKEN_INT64));
}

static void build_stackalloc_short(KrtIRBuilder* builder) {
    begin(builder, "f", 0, TOKEN_INT64, TOKEN_EOF, TOKEN_EOF);
    KrtIrNop(builder);
    KrtIRInst* inst = builder->current_block->last_inst;
    inst->opcode = KRT_IR_STACKALLOC;
    inst->operand_count = 1;
    inst->operands[0] = KrtIrInteger(16, TOKEN_INT64);
    KrtIrReturn(builder, KrtIrInteger(0, TOKEN_INT64));
}

static void build_arg_oob(KrtIRBuilder* builder) {
    begin(builder, "f", 1, TOKEN_INT64, TOKEN_INT64, TOKEN_EOF);
    KrtIrReturn(builder, KrtIrArg(builder, 5));
}

static void build_address_of_valid(KrtIRBuilder* builder) {
    begin(builder, "f", 1, TOKEN_INT64, TOKEN_INT64, TOKEN_EOF);
    KrtIrVarTypePush(builder, "x", TOKEN_INT64, 0);
    KrtIrStore(builder, "x", KrtIrInteger(7, TOKEN_INT64));
    KrtIrAddressOf(builder, KrtIrLoad(builder, "x"));
    KrtIrAddressOf(builder, KrtIrArg(builder, 0));
    KrtIrReturn(builder, KrtIrInteger(0, TOKEN_INT64));
}

static void build_stackalloc_valid(KrtIRBuilder* builder) {
    begin(builder, "f", 0, TOKEN_INT64, TOKEN_EOF, TOKEN_EOF);
    KrtIrStackAlloc(builder, KrtIrInteger(4, TOKEN_INT64), 8);
    KrtIrReturn(builder, KrtIrInteger(0, TOKEN_INT64));
}

static void build_arg_valid(KrtIRBuilder* builder) {
    begin(builder, "f", 2, TOKEN_INT64, TOKEN_INT64, TOKEN_INT128);
    KrtIrReturn(builder, KrtIrArg(builder, 0));
    begin(builder, "wide_arg", 2, TOKEN_INT128, TOKEN_INT64, TOKEN_INT128);
    KrtIrReturn(builder, KrtIrArg(builder, 1));
}

static int run_store_indirect(const char* path, int address_reg, int value_reg) {
    KROWriter* writer = kro_writer_create(KRO_ARCH_X86_64);
    if (!writer) {
        return 2;
    }
    KROCodegenContext ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.writer = writer;
    emit_store_indirect(&ctx, address_reg, value_reg, 8);
    bool ok = kro_write_file(writer, path);
    kro_writer_destroy(writer);
    return ok ? 0 : 2;
}

static int run_tail_null_name(void) {
    KROCodegenContext ctx;
    memset(&ctx, 0, sizeof(ctx));
    KrtIRFunction func;
    memset(&func, 0, sizeof(func));
    func.name = NULL;
    func.return_type = TOKEN_INT64;
    ctx.current_function = &func;
    KrtIRValue operand;
    memset(&operand, 0, sizeof(operand));
    operand.type = KRT_IR_VALUE_FUNCTION;
    operand.data.function_name = "f";
    KrtIRInst call;
    memset(&call, 0, sizeof(call));
    call.opcode = KRT_IR_CALL;
    call.operand_count = 1;
    call.operands = &operand;
    call.result.value_type = TOKEN_INT64;
    KrtIRInst* combine = NULL;
    KrtIRInst* ret = NULL;
    if (match_tail_return(&ctx, &call, &combine, &ret)) {
        return 1;
    }
    func.name = "f";
    if (match_tail_return(&ctx, &call, &combine, &ret)) {
        return 2;
    }
    func.param_count = 1;
    func.params = NULL;
    if (match_tail_return(&ctx, &call, &combine, &ret)) {
        return 3;
    }
    ctx.current_function = NULL;
    if (match_tail_return(&ctx, &call, &combine, &ret)) {
        return 4;
    }
    return 0;
}

static int run_null_string_const_index(void) {
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    if (!builder) {
        return 2;
    }
    begin(builder, "f", 0, TOKEN_STRING, TOKEN_EOF, TOKEN_EOF);
    KrtIrStringConst(builder, "skip");
    KrtIrStringConst(builder, "ok");
    builder->module->string_constants[0] = NULL;
    KROCodegenContext ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.writer = kro_writer_create(KRO_ARCH_X86_64);
    if (!ctx.writer) {
        KrtIrBuilderDestroy(builder);
        return 2;
    }
    bool ok = generate_data_section(&ctx, builder->module);
    int result = 0;
    if (!ok || !ctx.string_const_sym_indices || ctx.string_const_count != 2 || ctx.string_const_sym_indices[0] != -1 ||
        ctx.string_const_sym_indices[1] < 0) {
        result = 1;
    }
    KRT_FREE(ctx.string_const_sym_indices);
    kro_writer_destroy(ctx.writer);
    KrtIrBuilderDestroy(builder);
    return result;
}

static void build_string_const_invalid(KrtIRBuilder* builder) {
    begin(builder, "f", 0, TOKEN_INT64, TOKEN_EOF, TOKEN_EOF);
    KrtIrReturn(builder, KrtIrInteger(0, TOKEN_INT64));
    KrtIRInst* ret = builder->current_block->last_inst;
    if (ret && ret->operand_count >= 1) {
        KrtIRValue bad;
        memset(&bad, 0, sizeof(bad));
        bad.type = KRT_IR_VALUE_STRING_CONST;
        bad.value_type = TOKEN_INT64;
        bad.data.string_const_id = 99;
        ret->operands[0] = bad;
    }
}

static void build_function_null_name(KrtIRBuilder* builder) {
    begin(builder, "f", 0, TOKEN_INT64, TOKEN_EOF, TOKEN_EOF);
    KrtIrReturn(builder, KrtIrInteger(0, TOKEN_INT64));
    KrtIRInst* ret = builder->current_block->last_inst;
    if (ret && ret->operand_count >= 1) {
        KrtIRValue bad;
        memset(&bad, 0, sizeof(bad));
        bad.type = KRT_IR_VALUE_FUNCTION;
        bad.value_type = TOKEN_INT64;
        bad.data.function_name = NULL;
        ret->operands[0] = bad;
    }
}

static int run_symbol_errors(const char* path) {
    KROWriter* writer = kro_writer_create(KRO_ARCH_X86_64);
    if (!writer) {
        return 2;
    }
    KROCodegenContext ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.writer = writer;
    emit_load_string_addr_to_reg(&ctx, -1, 0);
    printf("bad_symbol_failed=%d\n", ctx.failed);
    ctx.failed = false;
    emit_jump_to_block(&ctx, NULL);
    printf("jump_failed=%d\n", ctx.failed);
    ctx.failed = false;
    emit_cond_jump_to_block(&ctx, 0, NULL);
    printf("cond_jump_failed=%d\n", ctx.failed);
    kro_writer_destroy(writer);
    (void)path;
    return 0;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        return 2;
    }
    if (strcmp(argv[1], "null_string_const_index") == 0) {
        return run_null_string_const_index();
    }
    if (strcmp(argv[1], "store_indirect") == 0) {
        if (argc < 5) {
            return 2;
        }
        return run_store_indirect(argv[2], atoi(argv[3]), atoi(argv[4]));
    }
    if (strcmp(argv[1], "tail_null_name") == 0) {
        return run_tail_null_name();
    }
    if (strcmp(argv[1], "symbol_errors") == 0) {
        return run_symbol_errors(argc > 2 ? argv[2] : NULL);
    }
    if (argc < 3) {
        return 2;
    }
    const char* scenario = argv[1];
    const char* path = argv[2];
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    if (!builder) {
        return 2;
    }
    bool expect_ok = false;
    if (strcmp(scenario, "address_of_no_operands") == 0) {
        build_address_of_no_operands(builder);
    } else if (strcmp(scenario, "address_of_bad_storage") == 0) {
        build_address_of_bad_storage(builder);
    } else if (strcmp(scenario, "address_of_arg_oob") == 0) {
        build_address_of_arg_oob(builder);
    } else if (strcmp(scenario, "address_of_null_var") == 0) {
        build_address_of_null_var(builder);
    } else if (strcmp(scenario, "stackalloc_short") == 0) {
        build_stackalloc_short(builder);
    } else if (strcmp(scenario, "arg_oob") == 0) {
        build_arg_oob(builder);
    } else if (strcmp(scenario, "address_of_valid") == 0) {
        expect_ok = true;
        build_address_of_valid(builder);
    } else if (strcmp(scenario, "stackalloc_valid") == 0) {
        expect_ok = true;
        build_stackalloc_valid(builder);
    } else if (strcmp(scenario, "arg_valid") == 0) {
        expect_ok = true;
        build_arg_valid(builder);
    } else if (strcmp(scenario, "string_const_invalid") == 0) {
        build_string_const_invalid(builder);
    } else if (strcmp(scenario, "function_null_name") == 0) {
        build_function_null_name(builder);
    } else {
        KrtIrBuilderDestroy(builder);
        return 2;
    }
    bool ok = KrtKrtGenerate(NULL, path, builder->module);
    KrtIrBuilderDestroy(builder);
    return ok == expect_ok ? 0 : 1;
}
