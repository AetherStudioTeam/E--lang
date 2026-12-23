"""Regression coverage for the W2 x86-64 NASM backend fixes."""
import os
from pathlib import Path
import platform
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

static KrtIRValue typed(KrtIRBuilder* builder, KrtIRValue value, KrtTokenType type) {
    return KrtIrTyped(builder, value, type);
}

static void emit_binary_function(KrtIRBuilder* builder, const char* name, KrtIROpcode op, KrtTokenType type) {
    const char* names[2] = {"a", "b"};
    KrtTokenType types[2] = {type, type};
    begin_function(builder, name, 2, names, types, type);
    KrtIRValue a = KrtIrArg(builder, 0);
    KrtIRValue b = KrtIrArg(builder, 1);
    KrtIRValue result;
    switch (op) {
    case KRT_IR_DIV:
        result = KrtIrDiv(builder, a, b);
        break;
    case KRT_IR_MOD:
        result = KrtIrMod(builder, a, b);
        break;
    case KRT_IR_LSHIFT:
        result = KrtIrLshift(builder, a, b);
        break;
    case KRT_IR_RSHIFT:
        result = KrtIrRshift(builder, a, b);
        break;
    default:
        result = KrtIrAdd(builder, a, b);
        break;
    }
    KrtIrReturn(builder, typed(builder, result, type));
}

static void emit_compare_function(KrtIRBuilder* builder, const char* name, KrtIROpcode op,
                                  KrtTokenType lhs_type, KrtTokenType rhs_type) {
    const char* names[2] = {"a", "b"};
    KrtTokenType types[2] = {lhs_type, rhs_type};
    begin_function(builder, name, 2, names, types, TOKEN_INT64);
    KrtIRValue a = KrtIrArg(builder, 0);
    KrtIRValue b = KrtIrArg(builder, 1);
    KrtIRValue cmp = KrtIrCompare(builder, op, a, b);
    KrtIRValue out = KrtIrCast(builder, cmp, TOKEN_INT64);
    KrtIrReturn(builder, out);
}

static void emit_target(KrtIRBuilder* builder) {
    const char* names[2] = {"a", "b"};
    KrtTokenType types[2] = {TOKEN_INT64, TOKEN_INT64};
    begin_function(builder, "target", 2, names, types, TOKEN_INT64);
    KrtIRValue a = KrtIrArg(builder, 0);
    KrtIRValue b = KrtIrArg(builder, 1);
    KrtIRValue doubled = typed(builder, KrtIrMul(builder, a, KrtIrInteger((KrtUInt128)2, TOKEN_INT64)), TOKEN_INT64);
    KrtIRValue sum = typed(builder, KrtIrAdd(builder, doubled, b), TOKEN_INT64);
    KrtIrReturn(builder, sum);
}

static int emit_normal(const char* path) {
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    if (!builder) {
        return 2;
    }
    emit_target(builder);

    emit_binary_function(builder, "div_q", KRT_IR_DIV, TOKEN_INT64);
    emit_binary_function(builder, "mod_r", KRT_IR_MOD, TOKEN_INT64);
    emit_binary_function(builder, "udiv_q", KRT_IR_DIV, TOKEN_UINT64);
    emit_binary_function(builder, "umod_r", KRT_IR_MOD, TOKEN_UINT64);
    emit_binary_function(builder, "div32_q", KRT_IR_DIV, TOKEN_INT32);
    emit_binary_function(builder, "mod32_r", KRT_IR_MOD, TOKEN_INT32);
    emit_binary_function(builder, "udiv32_q", KRT_IR_DIV, TOKEN_UINT32);
    emit_binary_function(builder, "umod32_r", KRT_IR_MOD, TOKEN_UINT32);

    emit_binary_function(builder, "shl64", KRT_IR_LSHIFT, TOKEN_INT64);
    emit_binary_function(builder, "shr64", KRT_IR_RSHIFT, TOKEN_INT64);
    emit_binary_function(builder, "shr64u", KRT_IR_RSHIFT, TOKEN_UINT64);
    emit_binary_function(builder, "shl32", KRT_IR_LSHIFT, TOKEN_INT32);
    emit_binary_function(builder, "shr32", KRT_IR_RSHIFT, TOKEN_INT32);
    emit_binary_function(builder, "shr32u", KRT_IR_RSHIFT, TOKEN_UINT32);
    emit_binary_function(builder, "shr8", KRT_IR_RSHIFT, TOKEN_INT8);
    emit_binary_function(builder, "shr8u", KRT_IR_RSHIFT, TOKEN_UINT8);

    emit_compare_function(builder, "fcmp_lt", KRT_IR_FLT, TOKEN_FLOAT64, TOKEN_FLOAT64);
    emit_compare_function(builder, "fcmp_le", KRT_IR_FLE, TOKEN_FLOAT64, TOKEN_FLOAT64);
    emit_compare_function(builder, "fcmp_gt", KRT_IR_FGT, TOKEN_FLOAT64, TOKEN_FLOAT64);
    emit_compare_function(builder, "fcmp_ge", KRT_IR_FGE, TOKEN_FLOAT64, TOKEN_FLOAT64);
    emit_compare_function(builder, "fcmp_eq", KRT_IR_FEQ, TOKEN_FLOAT64, TOKEN_FLOAT64);
    emit_compare_function(builder, "fcmp_ne", KRT_IR_FNE, TOKEN_FLOAT64, TOKEN_FLOAT64);
    emit_compare_function(builder, "fcmp_lt_mixed", KRT_IR_FLT, TOKEN_FLOAT32, TOKEN_FLOAT64);
    emit_compare_function(builder, "fcmp_ge_mixed", KRT_IR_FGE, TOKEN_FLOAT32, TOKEN_FLOAT64);

    emit_compare_function(builder, "cmp_mixed", KRT_IR_LT, TOKEN_INT32, TOKEN_UINT64);
    emit_compare_function(builder, "cmp_mixed2", KRT_IR_LT, TOKEN_UINT32, TOKEN_INT64);

    {
        const char* names[2] = {"a", "b"};
        KrtTokenType types[2] = {TOKEN_INT32, TOKEN_UINT64};
        begin_function(builder, "div_mixed", 2, names, types, TOKEN_UINT64);
        KrtIRValue a = KrtIrArg(builder, 0);
        KrtIRValue b = KrtIrArg(builder, 1);
        KrtIRValue result = typed(builder, KrtIrDiv(builder, a, b), TOKEN_UINT64);
        KrtIrReturn(builder, result);
    }
    {
        const char* names[2] = {"a", "b"};
        KrtTokenType types[2] = {TOKEN_INT64, TOKEN_INT64};
        begin_function(builder, "call_preserve", 2, names, types, TOKEN_INT64);
        KrtIRValue a = KrtIrArg(builder, 0);
        KrtIRValue b = KrtIrArg(builder, 1);
        KrtIRValue t1 = typed(builder, KrtIrAdd(builder, a, KrtIrInteger((KrtUInt128)1, TOKEN_INT64)), TOKEN_INT64);
        KrtIRValue args[2] = {t1, b};
        KrtIRValue call = KrtIrCall(builder, "target", args, 2);
        KrtIRValue sum = typed(builder, KrtIrAdd(builder, t1, call), TOKEN_INT64);
        KrtIrReturn(builder, sum);
    }
    {
        begin_function(builder, "call_c_many", 0, NULL, NULL, TOKEN_INT64);
        KrtIRValue args[8];
        for (int i = 0; i < 8; i++) {
            args[i] = KrtIrInteger((KrtUInt128)(i + 1), TOKEN_INT64);
        }
        KrtIRValue call = KrtIrCall(builder, "c_sum8", args, 8);
        KrtIrReturn(builder, typed(builder, call, TOKEN_INT64));
    }
    {
        begin_function(builder, "ext_ref", 0, NULL, NULL, TOKEN_UINT64);
        KrtIRValue fn = {0};
        fn.type = KRT_IR_VALUE_FUNCTION;
        fn.value_type = TOKEN_UINT64;
        fn.data.function_name = "external_helper";
        KrtIrReturn(builder, fn);
    }
    {
        begin_function(builder, "indirect_temp", 0, NULL, NULL, TOKEN_INT64);
        KrtIRValue fn = {0};
        fn.type = KRT_IR_VALUE_FUNCTION;
        fn.value_type = TOKEN_UINT64;
        fn.data.function_name = "target";
        KrtIRValue callee = KrtIrCast(builder, fn, TOKEN_UINT64);
        KrtSourceType two_types[2] = {{.token = TOKEN_INT64}, {.token = TOKEN_INT64}};
        KrtFunctionType signature = {.result = {.token = TOKEN_INT64}, .parameters = two_types, .parameter_count = 2};
        KrtIRValue args[3] = {KrtIrInteger((KrtUInt128)3, TOKEN_INT64), KrtIrInteger((KrtUInt128)4, TOKEN_INT64),
                              KrtIrCast(builder, KrtIrInteger((KrtUInt128)0, TOKEN_UINT64), TOKEN_UINT64)};
        KrtIRValue indirect = KrtIrCallIndirect(builder, callee, args, 3, &signature);
        KrtIrReturn(builder, indirect);
    }
    {
        const char* names[1] = {"base"};
        KrtTokenType types[1] = {TOKEN_UINT64};
        begin_function(builder, "neg_offset", 1, names, types, TOKEN_INT64);
        KrtIRValue base = KrtIrArg(builder, 0);
        KrtIRValue loaded = typed(builder, KrtIrLoadPtrSized(builder, base, -16, 8), TOKEN_UINT64);
        KrtIRValue value = KrtIrCast(builder, KrtIrInteger((KrtUInt128)0x11223344ULL, TOKEN_UINT64), TOKEN_INT32);
        KrtIrStorePtrSized(builder, base, -8, value, 4);
        KrtIRValue stored = typed(builder, KrtIrLoadPtrSized(builder, base, -8, 4), TOKEN_INT32);
        KrtIRValue sum = typed(builder, KrtIrAdd(builder, KrtIrCast(builder, loaded, TOKEN_INT64),
                                                 KrtIrCast(builder, stored, TOKEN_INT64)), TOKEN_INT64);
        KrtIrReturn(builder, sum);
    }
    {
        const char* names[1] = {"base"};
        KrtTokenType types[1] = {TOKEN_UINT64};
        begin_function(builder, "array_sizes", 1, names, types, TOKEN_INT64);
        KrtIRValue base = KrtIrArg(builder, 0);
        KrtIrArrayStoreSized(builder, base, KrtIrInteger((KrtUInt128)3, TOKEN_INT64),
                             KrtIrInteger((KrtUInt128)0x7f, TOKEN_INT8), 1);
        KrtIrArrayStoreSized(builder, base, KrtIrInteger((KrtUInt128)2, TOKEN_INT64),
                             KrtIrInteger((KrtUInt128)0x1234, TOKEN_INT16), 2);
        KrtIrArrayStoreSized(builder, base, KrtIrInteger((KrtUInt128)4, TOKEN_INT64),
                             KrtIrInteger((KrtUInt128)0x55667788ULL, TOKEN_INT32), 4);
        KrtIrArrayStoreSized(builder, base, KrtIrInteger((KrtUInt128)3, TOKEN_INT64),
                             KrtIrInteger((KrtUInt128)0x0102030405060708ULL, TOKEN_UINT64), 8);
        KrtIrReturn(builder, KrtIrInteger((KrtUInt128)0, TOKEN_INT64));
    }
    {
        const char* names[1] = {"base"};
        KrtTokenType types[1] = {TOKEN_UINT64};
        begin_function(builder, "load_sizes", 1, names, types, TOKEN_INT64);
        KrtIRValue base = KrtIrArg(builder, 0);
        KrtIRValue i8 = typed(builder, KrtIrLoadPtrSized(builder, base, 0, 1), TOKEN_INT8);
        KrtIRValue u16 = typed(builder, KrtIrLoadPtrSized(builder, base, 2, 2), TOKEN_UINT16);
        KrtIRValue i32 = typed(builder, KrtIrLoadPtrSized(builder, base, 4, 4), TOKEN_INT32);
        KrtIRValue u32 = typed(builder, KrtIrLoadPtrSized(builder, base, 8, 4), TOKEN_UINT32);
        KrtIRValue u64 = typed(builder, KrtIrLoadPtrSized(builder, base, 16, 8), TOKEN_UINT64);
        KrtIRValue sum = typed(builder, KrtIrAdd(builder, KrtIrCast(builder, i8, TOKEN_INT64),
                                                 KrtIrCast(builder, u16, TOKEN_INT64)), TOKEN_INT64);
        sum = typed(builder, KrtIrAdd(builder, sum, KrtIrCast(builder, i32, TOKEN_INT64)), TOKEN_INT64);
        sum = typed(builder, KrtIrAdd(builder, sum, KrtIrCast(builder, u32, TOKEN_INT64)), TOKEN_INT64);
        sum = typed(builder, KrtIrAdd(builder, sum, KrtIrCast(builder, u64, TOKEN_INT64)), TOKEN_INT64);
        KrtIrReturn(builder, sum);
    }
    {
        begin_function(builder, "string_escapes", 0, NULL, NULL, TOKEN_INT64);
        (void)KrtIrStringConst(builder, "");
        (void)KrtIrStringConst(builder, "a\\b\"c'd");
        KrtIrReturn(builder, KrtIrInteger((KrtUInt128)0, TOKEN_INT64));
    }
    {
        begin_function(builder, "vars_many", 0, NULL, NULL, TOKEN_INT64);
        char name[32];
        for (int i = 0; i < 120; i++) {
            snprintf(name, sizeof(name), "v%d", i);
            KrtIrStore(builder, name, KrtIrInteger((KrtUInt128)i, TOKEN_INT64));
        }
        KrtIRValue sum = KrtIrInteger((KrtUInt128)0, TOKEN_INT64);
        for (int i = 0; i < 120; i++) {
            snprintf(name, sizeof(name), "v%d", i);
            KrtIRValue loaded = KrtIrLoad(builder, name);
            sum = typed(builder, KrtIrAdd(builder, sum, loaded), TOKEN_INT64);
        }
        KrtIrReturn(builder, sum);
    }
    {
        begin_function(builder, "vars_long", 0, NULL, NULL, TOKEN_INT64);
        char name1[128];
        char name2[128];
        memset(name1, 'a', 80);
        name1[80] = '\0';
        strcpy(name1 + 80, "_one");
        memset(name2, 'a', 80);
        name2[80] = '\0';
        strcpy(name2 + 80, "_two");
        KrtIrStore(builder, name1, KrtIrInteger((KrtUInt128)11, TOKEN_INT64));
        KrtIrStore(builder, name2, KrtIrInteger((KrtUInt128)22, TOKEN_INT64));
        KrtIRValue one = KrtIrLoad(builder, name1);
        KrtIRValue two = KrtIrLoad(builder, name2);
        KrtIRValue sum = typed(builder, KrtIrAdd(builder, one, two), TOKEN_INT64);
        KrtIrReturn(builder, sum);
    }

    int status = generate_to(builder, path);
    KrtIrBuilderDestroy(builder);
    return status;
}

static int emit_errors(const char* path) {
    int status = 0;
    {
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
        KrtIrStorePtrSized(builder, base, 0, KrtIrInteger((KrtUInt128)1, TOKEN_INT64), 16);
        KrtIrReturn(builder, KrtIrInteger((KrtUInt128)0, TOKEN_INT64));
        status = generate_to(builder, path);
        KrtIrBuilderDestroy(builder);
    }
    if (!status) {
        KrtIRBuilder* builder = KrtIrBuilderCreate();
        const char* names[1] = {"base"};
        const KrtTokenType types[1] = {TOKEN_UINT64};
        begin_function(builder, "f_wide_array", 1, names, types, TOKEN_INT64);
        KrtIRValue base = KrtIrArg(builder, 0);
        KrtIrArrayStoreSized(builder, base, KrtIrInteger((KrtUInt128)0, TOKEN_INT64),
                             KrtIrInteger((KrtUInt128)1, TOKEN_INT64), 16);
        KrtIrReturn(builder, KrtIrInteger((KrtUInt128)0, TOKEN_INT64));
        status = generate_to(builder, path);
        KrtIrBuilderDestroy(builder);
    }
    if (!status) {
        KrtIRBuilder* builder = KrtIrBuilderCreate();
        const char* names[1] = {"base"};
        const KrtTokenType types[1] = {TOKEN_UINT64};
        begin_function(builder, "f_bad_load_size", 1, names, types, TOKEN_INT64);
        KrtIRValue base = KrtIrArg(builder, 0);
        KrtIrReturn(builder, KrtIrCast(builder, KrtIrLoadPtrSized(builder, base, 0, 3), TOKEN_INT64));
        status = generate_to(builder, path);
        KrtIrBuilderDestroy(builder);
    }
    if (!status) {
        KrtIRBuilder* builder = KrtIrBuilderCreate();
        const char* names[1] = {"base"};
        const KrtTokenType types[1] = {TOKEN_UINT64};
        begin_function(builder, "f_bad_store_size", 1, names, types, TOKEN_INT64);
        KrtIRValue base = KrtIrArg(builder, 0);
        KrtIrStorePtrSized(builder, base, 0, KrtIrInteger((KrtUInt128)1, TOKEN_INT64), 3);
        KrtIrReturn(builder, KrtIrInteger((KrtUInt128)0, TOKEN_INT64));
        status = generate_to(builder, path);
        KrtIrBuilderDestroy(builder);
    }
    if (!status) {
        KrtIRBuilder* builder = KrtIrBuilderCreate();
        const char* names[1] = {"base"};
        const KrtTokenType types[1] = {TOKEN_UINT64};
        begin_function(builder, "f_bad_array_size", 1, names, types, TOKEN_INT64);
        KrtIRValue base = KrtIrArg(builder, 0);
        KrtIrArrayStoreSized(builder, base, KrtIrInteger((KrtUInt128)0, TOKEN_INT64),
                             KrtIrInteger((KrtUInt128)1, TOKEN_INT64), 3);
        KrtIrReturn(builder, KrtIrInteger((KrtUInt128)0, TOKEN_INT64));
        status = generate_to(builder, path);
        KrtIrBuilderDestroy(builder);
    }
    if (!status) {
        KrtIRBuilder* builder = KrtIrBuilderCreate();
        const char* names[1] = {"base"};
        const KrtTokenType types[1] = {TOKEN_UINT64};
        begin_function(builder, "f_bad_offset", 1, names, types, TOKEN_INT64);
        KrtIRValue base = KrtIrArg(builder, 0);
        KrtIRValue load = KrtIrLoadPtrSized(builder, base, 0, 8);
        KrtIRInst* inst = KrtIrBlockGetLastInst(builder->current_block);
        if (inst && inst->operand_count >= 2) {
            inst->operands[1].data.imm = 1.5;
        }
        KrtIrReturn(builder, KrtIrCast(builder, load, TOKEN_INT64));
        status = generate_to(builder, path);
        KrtIrBuilderDestroy(builder);
    }
    if (!status) {
        KrtIRBuilder* builder = KrtIrBuilderCreate();
        const char* names[1] = {"base"};
        const KrtTokenType types[1] = {TOKEN_UINT64};
        begin_function(builder, "f_huge_offset", 1, names, types, TOKEN_INT64);
        KrtIRValue base = KrtIrArg(builder, 0);
        KrtIRValue load = KrtIrLoadPtrSized(builder, base, 0, 8);
        KrtIRInst* inst = KrtIrBlockGetLastInst(builder->current_block);
        if (inst && inst->operand_count >= 2) {
            inst->operands[1].data.imm = 1e30;
        }
        KrtIrReturn(builder, KrtIrCast(builder, load, TOKEN_INT64));
        status = generate_to(builder, path);
        KrtIrBuilderDestroy(builder);
    }
    if (!status) {
        KrtIRBuilder* builder = KrtIrBuilderCreate();
        const char* names[1] = {"base"};
        const KrtTokenType types[1] = {TOKEN_UINT64};
        begin_function(builder, "f_void_store", 1, names, types, TOKEN_INT64);
        KrtIRValue base = KrtIrArg(builder, 0);
        KrtIRValue void_value = {0};
        void_value.type = KRT_IR_VALUE_VOID;
        KrtIrStorePtrSized(builder, base, 0, void_value, 8);
        KrtIrReturn(builder, KrtIrInteger((KrtUInt128)0, TOKEN_INT64));
        status = generate_to(builder, path);
        KrtIrBuilderDestroy(builder);
    }
    if (!status) {
        KrtIRBuilder* builder = KrtIrBuilderCreate();
        const char* names[1] = {"base"};
        const KrtTokenType types[1] = {TOKEN_UINT64};
        begin_function(builder, "f_bad_size_type", 1, names, types, TOKEN_INT64);
        KrtIRValue base = KrtIrArg(builder, 0);
        KrtIRValue load = KrtIrLoadPtrSized(builder, base, 0, 8);
        KrtIRInst* inst = KrtIrBlockGetLastInst(builder->current_block);
        if (inst && inst->operand_count >= 3) {
            inst->operands[2].type = KRT_IR_VALUE_TEMP;
            inst->operands[2].data.index = 0;
        }
        KrtIrReturn(builder, KrtIrCast(builder, load, TOKEN_INT64));
        status = generate_to(builder, path);
        KrtIrBuilderDestroy(builder);
    }
    return status;
}

static int emit_regalloc_checks(void) {
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    if (!builder) {
        return 2;
    }
    KrtIRFunction* func = KrtIrFunctionCreate(builder, "loop_regs", NULL, 0, TOKEN_INT64);
    if (!func) {
        KrtIrBuilderDestroy(builder);
        return 2;
    }
    KrtIrFunctionSetEntry(builder, func);
    builder->temp_counter = 0;
    KrtIRBasicBlock* entry = builder->current_block;
    KrtIRBasicBlock* header = KrtIrBlockCreate(builder, "header");
    KrtIRBasicBlock* body = KrtIrBlockCreate(builder, "body");
    KrtIRBasicBlock* exit_block = KrtIrBlockCreate(builder, "exit");

    KrtIrBlockSetCurrent(builder, body);
    KrtIRValue b_def = typed(builder, KrtIrAdd(builder, KrtIrInteger((KrtUInt128)1, TOKEN_INT64),
                                               KrtIrInteger((KrtUInt128)0, TOKEN_INT64)), TOKEN_INT64);
    int b_index = b_def.data.index;

    KrtIrBlockSetCurrent(builder, entry);
    KrtIRValue a_def = typed(builder, KrtIrAdd(builder, KrtIrInteger((KrtUInt128)2, TOKEN_INT64),
                                               KrtIrInteger((KrtUInt128)0, TOKEN_INT64)), TOKEN_INT64);
    KrtIrJump(builder, header);

    KrtIrBlockSetCurrent(builder, header);
    KrtIRValue b_use = {0};
    b_use.type = KRT_IR_VALUE_TEMP;
    b_use.value_type = TOKEN_INT64;
    b_use.data.index = b_index;
    KrtIRValue c = typed(builder, KrtIrAdd(builder, b_use, KrtIrInteger((KrtUInt128)1, TOKEN_INT64)), TOKEN_INT64);
    KrtIRValue d = typed(builder, KrtIrAdd(builder, a_def, c), TOKEN_INT64);
    KrtIRValue cond = KrtIrCompare(builder, KRT_IR_LT, d, KrtIrInteger((KrtUInt128)100, TOKEN_INT64));
    KrtIrBranch(builder, cond, body, exit_block);

    KrtIrBlockSetCurrent(builder, body);
    KrtIRValue b_redef = typed(builder, KrtIrAdd(builder, d, KrtIrInteger((KrtUInt128)0, TOKEN_INT64)), TOKEN_INT64);
    KrtIRInst* last = KrtIrBlockGetLastInst(body);
    if (last) {
        last->result.data.index = b_index;
    }
    b_redef.data.index = b_index;
    KrtIrJump(builder, header);

    KrtIrBlockSetCurrent(builder, exit_block);
    KrtIrReturn(builder, d);

    RegAllocResult* alloc = x86_allocate_registers(func);
    if (!alloc) {
        printf("loop_alloc=null\n");
    } else {
        const char* ra = regalloc_get_reg_name(alloc, a_def.data.index);
        const char* rb = regalloc_get_reg_name(alloc, b_index);
        printf("loop_a=%s loop_b=%s\n", ra ? ra : "spill", rb ? rb : "spill");
        x86_regalloc_destroy(alloc);
    }
    KrtIrBuilderDestroy(builder);

    builder = KrtIrBuilderCreate();
    if (!builder) {
        return 2;
    }
    KrtIRParam params[260];
    char names[260][16];
    memset(params, 0, sizeof(params));
    for (int i = 0; i < 260; i++) {
        snprintf(names[i], sizeof(names[i]), "p%d", i);
        params[i].name = names[i];
        params[i].type = TOKEN_INT64;
    }
    func = KrtIrFunctionCreate(builder, "many_args", params, 260, TOKEN_INT64);
    if (!func) {
        printf("arg_alloc=create_failed\n");
    } else {
        KrtIrFunctionSetEntry(builder, func);
        builder->temp_counter = 0;
        KrtIrReturn(builder, KrtIrArg(builder, 259));
        alloc = x86_allocate_registers(func);
        printf("arg_alloc=%s\n", alloc ? "ok" : "null");
        if (alloc) {
            x86_regalloc_destroy(alloc);
        }
    }
    KrtIrBuilderDestroy(builder);
    return 0;
}

int main(int argc, char** argv) {
    if (argc >= 2 && strcmp(argv[1], "errors") == 0) {
        return emit_errors(argc >= 3 ? argv[2] : "/dev/null");
    }
    if (argc >= 2 && strcmp(argv[1], "regalloc") == 0) {
        return emit_regalloc_checks();
    }
    if (argc >= 2 && strcmp(argv[1], "normal") == 0) {
        return emit_normal(argc >= 3 ? argv[2] : "/dev/null");
    }
    if (argc < 2) {
        return 64;
    }
    return emit_normal(argv[1]);
}
'''


IR_DRIVER = r'''
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern long div_q(long a, long b);
extern long mod_r(long a, long b);
extern unsigned long udiv_q(unsigned long a, unsigned long b);
extern unsigned long umod_r(unsigned long a, unsigned long b);
extern int div32_q(int a, int b);
extern int mod32_r(int a, int b);
extern unsigned int udiv32_q(unsigned int a, unsigned int b);
extern unsigned int umod32_r(unsigned int a, unsigned int b);
extern long shl64(long a, long b);
extern long shr64(long a, long b);
extern unsigned long shr64u(unsigned long a, unsigned long b);
extern int shl32(int a, int b);
extern int shr32(int a, int b);
extern unsigned int shr32u(unsigned int a, unsigned int b);
extern int shr8(int a, int b);
extern int shr8u(int a, int b);
extern long fcmp_lt(double a, double b);
extern long fcmp_le(double a, double b);
extern long fcmp_gt(double a, double b);
extern long fcmp_ge(double a, double b);
extern long fcmp_eq(double a, double b);
extern long fcmp_ne(double a, double b);
extern long fcmp_lt_mixed(double a, double b);
extern long fcmp_ge_mixed(double a, double b);
extern long cmp_mixed(int a, unsigned long b);
extern long cmp_mixed2(unsigned int a, long b);
extern unsigned long div_mixed(int a, unsigned long b);
extern long call_preserve(long a, long b);
extern long call_c_many(void);
extern unsigned long ext_ref(void);
extern long indirect_temp(void);
extern long neg_offset(unsigned long base);
extern long array_sizes(unsigned long base);
extern long load_sizes(unsigned long base);
extern long string_escapes(void);
extern long vars_many(void);
extern long vars_long(void);
extern long target(long a, long b);
extern long external_helper(void);

long external_helper(void) {
    return 7;
}

long c_sum8(long a, long b, long c, long d, long e, long f, long g, long h) {
    if ((((unsigned long)__builtin_frame_address(0)) & 15u) != 0) {
        return -1;
    }
    return a + b + c + d + e + f + g + h;
}

int main(void) {
    if (div_q(INT64_MIN, -1) != INT64_MIN) return 1;
    if (mod_r(INT64_MIN, -1) != 0) return 2;
    if (div_q(5, 0) != 0) return 3;
    if (mod_r(5, 0) != 5) return 4;
    if (div_q(-7, 2) != -3 || mod_r(-7, 2) != -1) return 5;
    if (udiv_q(7, 0) != 0 || umod_r(7, 0) != 7) return 6;
    if (udiv_q(UINT64_MAX, 2) != UINT64_MAX / 2) return 7;
    if (div32_q(INT32_MIN, -1) != INT32_MIN) return 8;
    if (mod32_r(INT32_MIN, -1) != 0) return 9;
    if (div32_q(5, 0) != 0 || mod32_r(5, 0) != 5) return 10;
    if (udiv32_q(7, 0) != 0 || umod32_r(7, 0) != 7) return 11;

    if (shl64(1, 63) != INT64_MIN || shl64(1, 64) != 0 || shl64(1, 100) != 0) return 12;
    if (shr64(-8, 1) != -4 || shr64(-1, 64) != -1 || shr64(1, 64) != 0) return 13;
    if (shr64(INT64_MIN, 63) != -1) return 14;
    if (shr64u(0x8000000000000000ULL, 1) != 0x4000000000000000ULL || shr64u(0x8000000000000000ULL, 64) != 0) return 15;
    if (shl32(1, 31) != INT32_MIN || shl32(1, 32) != 0 || shl32(1, 40) != 0) return 16;
    if (shr32(-8, 1) != -4 || shr32(-1, 32) != -1 || shr32(1, 32) != 0) return 17;
    if (shr32u(0x80000000u, 1) != 0x40000000u || shr32u(0x80000000u, 32) != 0) return 18;
    if (shr8(-128, 1) != -64 || shr8(-1, 8) != -1) return 19;
    if (shr8u(0x80, 1) != 0x40 || shr8u(0x80, 8) != 0) return 20;

    if (fcmp_lt(1.0, 2.0) != 1 || fcmp_lt(2.0, 1.0) != 0) return 21;
    if (fcmp_le(2.0, 2.0) != 1 || fcmp_le(3.0, 2.0) != 0) return 22;
    if (fcmp_gt(2.0, 1.0) != 1 || fcmp_gt(1.0, 2.0) != 0) return 23;
    if (fcmp_ge(2.0, 2.0) != 1 || fcmp_ge(1.0, 2.0) != 0) return 24;
    if (fcmp_eq(2.0, 2.0) != 1 || fcmp_eq(2.0, 3.0) != 0) return 25;
    if (fcmp_ne(2.0, 3.0) != 1 || fcmp_ne(2.0, 2.0) != 0) return 26;
    double nan = NAN;
    if (fcmp_lt(nan, 1.0) != 0 || fcmp_le(nan, 1.0) != 0 || fcmp_gt(nan, 1.0) != 0 ||
        fcmp_ge(nan, 1.0) != 0 || fcmp_eq(nan, nan) != 0 || fcmp_ne(nan, nan) != 1) return 27;
    if (fcmp_lt_mixed(1.5, 2.5) != 1 || fcmp_lt_mixed(2.5, 2.5) != 0) return 28;
    if (fcmp_ge_mixed(2.5, 2.5) != 1 || fcmp_ge_mixed(1.5, 2.5) != 0) return 29;

    if (cmp_mixed(-1, 1) != 0 || cmp_mixed(3, 5) != 1) return 30;
    if (cmp_mixed2(0xffffffffu, -1) != 0 || cmp_mixed2(3, 5) != 1) return 31;
    if (div_mixed(10, 3) != 3 || div_mixed(-1, 2) != 0x7fffffffffffffffULL) return 32;

    if (call_preserve(3, 4) != 16) return 33;
    if (call_c_many() != 36) return 34;
    if (ext_ref() != (unsigned long)(uintptr_t)&external_helper) return 35;
    if (indirect_temp() != 10) return 36;

    unsigned long buf[4] = {100, 0, 0, 0};
    if (neg_offset((unsigned long)buf + 16) != 100 + 0x11223344L) return 37;
    unsigned char* p = (unsigned char*)buf;
    if (p[8] != 0x44 || p[9] != 0x33 || p[10] != 0x22 || p[11] != 0x11) return 38;

    unsigned char abuf[40];
    memset(abuf, 0, sizeof(abuf));
    if (array_sizes((unsigned long)abuf) != 0) return 39;
    if (abuf[3] != 0x7f) return 40;
    if (abuf[4] != 0x34 || abuf[5] != 0x12) return 41;
    if (abuf[16] != 0x88 || abuf[17] != 0x77 || abuf[18] != 0x66 || abuf[19] != 0x55) return 42;
    if (abuf[24] != 0x08 || abuf[25] != 0x07 || abuf[26] != 0x06 || abuf[27] != 0x05 ||
        abuf[28] != 0x04 || abuf[29] != 0x03 || abuf[30] != 0x02 || abuf[31] != 0x01) return 43;

    unsigned char lbuf[24];
    memset(lbuf, 0, sizeof(lbuf));
    lbuf[0] = (unsigned char)-5;
    lbuf[2] = 0xef;
    lbuf[3] = 0xbe;
    lbuf[4] = 0x78;
    lbuf[5] = 0x56;
    lbuf[6] = 0x34;
    lbuf[7] = 0x12;
    lbuf[8] = 0xf0;
    lbuf[9] = 0xde;
    lbuf[10] = 0xbc;
    lbuf[11] = 0x9a;
    lbuf[16] = 0x88;
    lbuf[17] = 0x77;
    lbuf[18] = 0x66;
    lbuf[19] = 0x55;
    lbuf[20] = 0x44;
    lbuf[21] = 0x33;
    lbuf[22] = 0x22;
    lbuf[23] = 0x11;
    long lsum = -5 + 0xBEEF + 0x12345678 + 0x9ABCDEF0L + 0x1122334455667788LL;
    if (load_sizes((unsigned long)lbuf) != lsum) return 44;

    if (string_escapes() != 0) return 45;
    if (vars_many() != 7140) return 46;
    if (vars_long() != 33) return 47;
    return 0;
}
'''


class X86AsmW2Backend(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.ir_temp = tempfile.TemporaryDirectory(prefix="kairote-x86-w2-")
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

    def emit(self, mode, path=None):
        emitter = self.require_emitter()
        args = [str(emitter)]
        if mode:
            args.append(mode)
        if path is not None:
            args.append(str(path))
        result = subprocess.run(args, capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return result

    def assert_labels_defined(self, assembly):
        labels = set(re.findall(r"^([A-Za-z_]\w*):\s*$", assembly, re.M))
        targets = re.findall(r"^\s*(?:jmp|j\w+)\s+([A-Za-z_]\w*)\s*$", assembly, re.M)
        self.assertTrue(targets, "expected branch instructions in generated assembly")
        missing = [target for target in targets if target not in labels]
        self.assertEqual(missing, [], "branch targets without labels")

    def test_normal_assembly_shapes(self):
        with tempfile.TemporaryDirectory(prefix="kairote-x86-w2-shape-") as directory:
            asm_path = Path(directory) / "Normal.asm"
            self.emit("normal", asm_path)
            assembly = asm_path.read_text()
        self.assertNotIn("%", assembly)
        self.assert_labels_defined(assembly)
        self.assertIn("extern external_helper", assembly)
        self.assertIn("extern c_sum8", assembly)
        self.assertIn("lea rax, [rel target]", assembly)
        self.assertIn("call r11", assembly)
        self.assertIn("ucomisd", assembly)
        self.assertIn("setnp r11b", assembly)
        self.assertNotIn("setnp cl", assembly)
        self.assertNotIn("div_by_zero", assembly)
        self.assertIn("neg rax", assembly)
        self.assertIn("shr rax, cl", assembly)
        self.assertIn("sar rax, cl", assembly)
        self.assertRegex(assembly, r"movsx rax, byte \[rcx \+ rdx\]")
        self.assertRegex(assembly, r"movzx rax, word \[rcx \+ rdx\]")
        self.assertRegex(assembly, r"movsxd rax, dword \[rcx \+ rdx\]")
        self.assertRegex(assembly, r"mov eax, dword \[rcx \+ rdx\]")
        self.assertRegex(assembly, r"mov byte \[rcx \+ rdx\], al")
        self.assertRegex(assembly, r"mov word \[rcx \+ rdx\], ax")
        self.assertRegex(assembly, r"mov dword \[rcx \+ rdx\], eax")
        self.assertRegex(assembly, r"mov \[rcx \+ rdx\], rax")
        self.assertIn("imul rdx, rdx, 4", assembly)
        self.assertIn("imul rdx, rdx, 8", assembly)
        self.assertNotIn("imul rdx, rdx, 1", assembly)
        self.assertIn("db 0", assembly)
        self.assertIn("db 97, 92, 98, 34, 99, 39, 100, 0", assembly)

    def test_normal_program_executes_on_linux(self):
        nasm = os.environ.get("NASM") or shutil.which("nasm")
        cc = os.environ.get("CC") or shutil.which("cc") or shutil.which("gcc")
        if platform.system() != "Linux" or not nasm or not cc:
            self.skipTest("x86-64 ELF execution requires Linux with nasm and a C compiler")
        with tempfile.TemporaryDirectory(prefix="kairote-x86-w2-run-") as directory:
            work = Path(directory)
            asm_path = work / "Normal.asm"
            self.emit("normal", asm_path)
            assembly = asm_path.read_text()
            object_path = work / "Normal.o"
            driver_path = work / "Driver.c"
            binary_path = work / "Normal"
            assembled = subprocess.run(
                [nasm, "-f", "elf64", str(asm_path), "-o", str(object_path)],
                cwd=work, capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(assembled.returncode, 0, assembled.stdout + assembled.stderr + "\n" + assembly)
            driver_path.write_text(IR_DRIVER)
            linked = subprocess.run(
                [cc, "-O1", str(driver_path), str(object_path), "-no-pie", "-lm", "-o", str(binary_path)],
                cwd=work, capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(linked.returncode, 0, linked.stdout + linked.stderr + "\n" + assembly)
            executed = subprocess.run([str(binary_path)], cwd=work, capture_output=True, timeout=5)
            self.assertEqual(executed.returncode, 0, f"W2 harness exited with {executed.returncode}\n{assembly}")

    def test_errors_reports_invalid_sizes_and_offsets(self):
        with tempfile.TemporaryDirectory(prefix="kairote-x86-w2-errors-") as directory:
            asm_path = Path(directory) / "Errors.asm"
            result = self.emit("errors", asm_path)
        for message in (
            "128-bit pointer loads are not supported",
            "128-bit pointer stores are not supported",
            "128-bit array stores are not supported",
            "unsupported access size 3",
            "pointer offset must be an integer",
            "pointer offset is out of range",
            "non-void value operand",
            "access size operand must be an immediate",
        ):
            self.assertIn(message, result.stderr)
        self.assertGreaterEqual(result.stderr.count("unsupported access size 3"), 3)

    def test_regalloc_loop_interference_and_arg_indices(self):
        result = self.emit("regalloc")
        match = re.search(r"loop_a=(\S+) loop_b=(\S+)", result.stdout)
        self.assertIsNotNone(match, result.stdout + result.stderr)
        loop_a, loop_b = match.group(1), match.group(2)
        self.assertNotEqual(loop_a, "spill", result.stdout)
        self.assertNotEqual(loop_b, "spill", result.stdout)
        self.assertNotEqual(loop_a, loop_b, result.stdout)
        self.assertIn("arg_alloc=ok", result.stdout)


if __name__ == "__main__":
    unittest.main()
