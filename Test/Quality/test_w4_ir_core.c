#include "Compiler/Middle/Ir/IrOptimizer.h"
#include "Compiler/Middle/Ir/IrParamTable.h"
#include "Compiler/Middle/Ir/IrSsa.h"
#include <assert.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static KrtIRFunction* create_function(KrtIRBuilder* builder, const char* name, int param_count) {
    KrtIRParam params[2] = {{0}, {0}};
    assert(param_count <= 2);
    params[0].name = "a";
    params[0].type = TOKEN_INT32;
    params[1].name = "b";
    params[1].type = TOKEN_INT32;
    KrtIRFunction* function = KrtIrFunctionCreate(builder, name, params, param_count, TOKEN_INT32);
    assert(function);
    KrtIrFunctionSetEntry(builder, function);
    return function;
}

static int* alloc_int_array(KrtIRMemoryArena* arena, long long count) {
    int* ptr = NULL;
    KRT_IR_ALLOC_ARRAY_CHECKED(ptr, int, count, arena);
    return ptr;
}

static void check_alloc_array_checked(void) {
    KrtIRMemoryArena* arena = KrtIrArenaCreate(256);
    assert(arena);
    int* values = alloc_int_array(arena, 4);
    assert(values);
    for (int i = 0; i < 4; i++) {
        values[i] = i + 1;
    }
    assert(alloc_int_array(arena, -1) == NULL);
    assert(alloc_int_array(arena, (long long)(SIZE_MAX / sizeof(int) + 1)) == NULL);
    assert(alloc_int_array(arena, 0) == NULL);
    KrtIrArenaDestroy(arena);
}

static void check_pool_free_validation(void) {
    KrtIRMemoryArena* arena = KrtIrArenaCreate(256);
    assert(arena);
    KrtIRPoolManager manager;
    KrtIrPoolManagerInit(&manager, arena);

    void* inst = KrtIrPoolAlloc(&manager, KRT_POOL_INST);
    void* block = KrtIrPoolAlloc(&manager, KRT_POOL_BLOCK);
    assert(inst && block);

    KrtIrPoolFree(&manager, KRT_POOL_INST, inst);
    assert(manager.pools[KRT_POOL_INST].free_count == 1);
    KrtIrPoolFree(&manager, KRT_POOL_INST, inst);
    assert(manager.pools[KRT_POOL_INST].free_count == 1);

    KrtIrPoolFree(&manager, KRT_POOL_INST, block);
    assert(manager.pools[KRT_POOL_INST].free_count == 1);
    assert(manager.pools[KRT_POOL_BLOCK].free_count == 0);

    void* first = KrtIrPoolAlloc(&manager, KRT_POOL_INST);
    void* second = KrtIrPoolAlloc(&manager, KRT_POOL_INST);
    assert(first == inst);
    assert(second && second != first);
    assert(KrtIrPoolFragmentationRate(&manager, KRT_POOL_INST) >= 0);

    KrtIrPoolFree(&manager, KRT_POOL_BLOCK, block);
    assert(manager.pools[KRT_POOL_BLOCK].free_count == 1);
    KrtIrPoolFree(&manager, KRT_POOL_BLOCK, block);
    assert(manager.pools[KRT_POOL_BLOCK].free_count == 1);

    KrtIrPoolManagerDestroy(&manager);
    KrtIrArenaDestroy(arena);
}

static void check_param_table_destroy(void) {
    KrtIRMemoryArena* arena = KrtIrArenaCreate(256);
    assert(arena);
    KrtIRParamTable* table = KrtIrParamTableCreate(arena, 4);
    assert(table);
    assert(KrtIrParamTableAdd(table, "x", TOKEN_INT32, 0));
    assert(KrtIrParamTableAdd(table, "y", TOKEN_INT64, 1));
    assert(!KrtIrParamTableAdd(table, "x", TOKEN_INT32, 2));
    assert(KrtIrParamTableCount(table) == 2);
    KrtIRParamNode* node = KrtIrParamTableFind(table, "y");
    assert(node && node->index == 1 && node->type == TOKEN_INT64);

    KrtIrParamTableDestroy(table);
    assert(table->buckets == NULL && table->bucket_count == 0 && table->param_count == 0 && table->arena == NULL);
    assert(KrtIrParamTableCount(table) == 0);
    assert(KrtIrParamTableFind(table, "y") == NULL);
    assert(!KrtIrParamTableAdd(table, "z", TOKEN_INT32, 0));
    KrtIrParamTableDestroy(NULL);
    KrtIrArenaDestroy(arena);

    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    KrtIRFunction* function = create_function(builder, "ParamLookup", 1);
    KrtIRParamNode* copy = KrtIrFunctionFindParam(function, "a");
    assert(copy && copy->index == 0 && copy->name == function->params[0].name);
    KRT_FREE(copy);
    assert(KrtIrFunctionGetParamIndex(function, "a") == 0);
    assert(KrtIrFunctionGetParamIndex(function, "missing") == -1);
    KrtIrBuilderDestroy(builder);
}

static void check_optimizer_opt_all_and_stats(void) {
    assert(OPT_ALL == -1);
    assert((OptimizationFlags)OPT_ALL == UINT_MAX);

    IROptimizer optimizer = {0};
    optimizer.optimization_count = 11;
    optimizer.constant_fold_count = 2;
    optimizer.strength_reduce_count = 3;
    optimizer.dead_code_count = 4;
    optimizer.cse_count = 5;
    optimizer.function_inline_count = 6;
    optimizer.control_flow_count = 7;
    assert(ir_optimizer_get_total_optimizations(&optimizer) == 11);
    assert(ir_optimizer_get_constant_fold_count(&optimizer) == 2);
    assert(ir_optimizer_get_strength_reduce_count(&optimizer) == 3);
    assert(ir_optimizer_get_dead_code_count(&optimizer) == 4);
    assert(ir_optimizer_get_cse_count(&optimizer) == 5);
    assert(ir_optimizer_get_function_inline_count(&optimizer) == 6);
    assert(ir_optimizer_get_control_flow_count(&optimizer) == 7);

    fflush(stdout);
    int saved_stdout = dup(fileno(stdout));
    assert(saved_stdout >= 0);
    FILE* capture = tmpfile();
    assert(capture);
    assert(dup2(fileno(capture), fileno(stdout)) >= 0);
    ir_optimizer_print_stats(&optimizer);
    fflush(stdout);
    assert(dup2(saved_stdout, fileno(stdout)) >= 0);
    close(saved_stdout);
    rewind(capture);
    char output[4096];
    size_t length = fread(output, 1, sizeof(output) - 1, capture);
    output[length] = '\0';
    fclose(capture);
    assert(strstr(output, "Function inlining: 6") != NULL);
}

static void check_strength_reduction_copy(void) {
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    KrtIRFunction* function = create_function(builder, "StrengthCopy", 1);
    KrtIRValue product = KrtIrMul(builder, KrtIrArg(builder, 0), KrtIrImm(builder, 1));
    (void)product;
    KrtIRInst* mul = function->entry_block->last_inst;
    assert(mul && mul->opcode == KRT_IR_MUL && mul->operand_count == 2);
    assert(ir_optimize_strength_reduction(builder->module, NULL));
    assert(mul->opcode == KRT_IR_COPY);
    assert(mul->operand_count == 1);
    assert(mul->operands[0].type == KRT_IR_VALUE_ARG && mul->operands[0].data.index == 0);
    KrtIrBuilderDestroy(builder);
}

static void check_inline_untyped_imm(void) {
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    KrtIRFunction* callee = create_function(builder, "AddOne", 1);
    KrtIRValue sum = KrtIrAdd(builder, KrtIrArg(builder, 0), KrtIrImm(builder, 1));
    KrtIrReturn(builder, sum);
    assert(callee->entry_block->inst_count == 2);

    KrtIRFunction* caller = create_function(builder, "CallAddOne", 1);
    KrtIRValue argument = KrtIrArg(builder, 0);
    KrtIRValue call = KrtIrCall(builder, "AddOne", &argument, 1);
    KrtIRInst* call_inst = caller->entry_block->last_inst;
    assert(call_inst && call_inst->opcode == KRT_IR_CALL);
    KrtIrReturn(builder, call);

    IROptimizer stats = {0};
    assert(ir_optimize_function_inlining(builder->module, &stats));
    assert(stats.function_inline_count >= 1);
    bool found_add = false;
    bool found_call = false;
    for (KrtIRInst* inst = caller->entry_block->first_inst; inst; inst = inst->next) {
        if (inst->opcode == KRT_IR_CALL) {
            found_call = true;
        }
        if (inst->opcode == KRT_IR_ADD && inst->operand_count == 2 && inst->operands[1].type == KRT_IR_VALUE_IMM &&
            inst->operands[1].data.imm == 1.0) {
            found_add = true;
        }
    }
    assert(found_add && !found_call);
    KrtIrBuilderDestroy(builder);
}

static void check_cse_untyped_imm(void) {
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    KrtIRFunction* function = create_function(builder, "CseImm", 1);
    KrtIRValue first = KrtIrAdd(builder, KrtIrArg(builder, 0), KrtIrImm(builder, 1));
    KrtIRInst* first_inst = function->entry_block->last_inst;
    KrtIRValue second = KrtIrAdd(builder, KrtIrArg(builder, 0), KrtIrImm(builder, 1));
    KrtIRInst* second_inst = function->entry_block->last_inst;
    KrtIrReturn(builder, second);
    assert(first_inst && first_inst->opcode == KRT_IR_ADD);
    assert(second_inst && second_inst->opcode == KRT_IR_ADD);

    IROptimizer stats = {0};
    assert(ir_optimize_function_inlining(builder->module, &stats));
    int add_count = 0;
    KrtIRInst* ret = NULL;
    for (KrtIRInst* inst = function->entry_block->first_inst; inst; inst = inst->next) {
        if (inst->opcode == KRT_IR_ADD) {
            add_count++;
        }
        if (inst->opcode == KRT_IR_RETURN) {
            ret = inst;
        }
    }
    assert(add_count == 1);
    assert(ret && ret->operand_count == 1 && ret->operands[0].type == KRT_IR_VALUE_TEMP);
    assert(ret->operands[0].data.index == first.data.index);
    KrtIrBuilderDestroy(builder);
}

static void check_recursive_inline_continuation_branch(void) {
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    KrtIRFunction* function = create_function(builder, "RecBranch", 1);
    KrtIRBasicBlock* base = KrtIrBlockCreate(builder, "base");
    KrtIRBasicBlock* recurse = KrtIrBlockCreate(builder, "recurse");
    KrtIRBasicBlock* then_block = KrtIrBlockCreate(builder, "then");
    KrtIRBasicBlock* else_block = KrtIrBlockCreate(builder, "else");
    assert(base && recurse && then_block && else_block);

    KrtIRValue base_cond = KrtIrCompare(builder, KRT_IR_LE, KrtIrArg(builder, 0), KrtIrInteger(0, TOKEN_INT32));
    KrtIrBranch(builder, base_cond, base, recurse);
    KrtIrBlockSetCurrent(builder, base);
    KrtIrReturn(builder, KrtIrInteger(0, TOKEN_INT32));

    KrtIrBlockSetCurrent(builder, recurse);
    KrtIRValue arg1 = KrtIrSub(builder, KrtIrArg(builder, 0), KrtIrInteger(1, TOKEN_INT32));
    KrtIRValue call1 = KrtIrCall(builder, "RecBranch", &arg1, 1);
    KrtIRValue arg2 = KrtIrSub(builder, KrtIrArg(builder, 0), KrtIrInteger(2, TOKEN_INT32));
    KrtIRValue call2 = KrtIrCall(builder, "RecBranch", &arg2, 1);
    KrtIRValue sum = KrtIrAdd(builder, call1, call2);
    KrtIRValue branch_cond = KrtIrCompare(builder, KRT_IR_GT, sum, KrtIrInteger(0, TOKEN_INT32));
    KrtIrBranch(builder, branch_cond, then_block, else_block);
    KrtIrBlockSetCurrent(builder, then_block);
    KrtIrReturn(builder, KrtIrArg(builder, 0));
    KrtIrBlockSetCurrent(builder, else_block);
    KrtIrReturn(builder, KrtIrInteger(1, TOKEN_INT32));

    IROptimizer stats = {0};
    assert(ir_optimize_function_inlining(builder->module, &stats));
    assert(stats.function_inline_count > 0);
    assert(function->entry_block && function->entry_block->label);
    assert(strncmp(function->entry_block->label, "recursive_inline_", 17) == 0);
    KrtIrBuilderDestroy(builder);
}

static void check_ssa_construct_and_debug_output(void) {
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    KrtIRFunction* function = create_function(builder, "main", 1);
    KrtIRBasicBlock* then_block = KrtIrBlockCreate(builder, "then");
    KrtIRBasicBlock* else_block = KrtIrBlockCreate(builder, "else");
    KrtIRBasicBlock* join = KrtIrBlockCreate(builder, "join");
    assert(then_block && else_block && join);

    KrtIrStore(builder, "x", KrtIrImm(builder, 1));
    KrtIRValue cond = KrtIrCompare(builder, KRT_IR_LT, KrtIrArg(builder, 0), KrtIrInteger(0, TOKEN_INT32));
    KrtIrBranch(builder, cond, then_block, else_block);
    KrtIrBlockSetCurrent(builder, then_block);
    KrtIrStore(builder, "x", KrtIrImm(builder, 2));
    KrtIrJump(builder, join);
    KrtIrBlockSetCurrent(builder, else_block);
    KrtIrStore(builder, "x", KrtIrImm(builder, 3));
    KrtIrJump(builder, join);
    KrtIrBlockSetCurrent(builder, join);
    KrtIrReturn(builder, KrtIrLoad(builder, "x"));

    KrtIRSSABuilder* ssa = KrtIrSsaBuilderCreate(builder);
    assert(ssa);

    fflush(stderr);
    int saved_stderr = dup(fileno(stderr));
    assert(saved_stderr >= 0);
    FILE* capture = tmpfile();
    assert(capture);
    assert(dup2(fileno(capture), fileno(stderr)) >= 0);
    KrtIrSsaConstruct(ssa, function);
    KrtIRPhi* phi = KrtIrPhiFind(join, "x");
    KrtIrSsaLowerPhis(function, builder->arena);
    KrtIrSsaFullOptimize(function);
    fflush(stderr);
    assert(dup2(saved_stderr, fileno(stderr)) >= 0);
    close(saved_stderr);
    rewind(capture);
    char output[4096];
    size_t length = fread(output, 1, sizeof(output) - 1, capture);
    output[length] = '\0';
    fclose(capture);
    assert(strstr(output, "[LowerPhis]") == NULL);

    assert(phi && phi->pred_count == 2);
    assert(KrtIrSsaHasNoStore(function));
    KrtIrSsaBuilderDestroy(ssa);
    KrtIrBuilderDestroy(builder);

    builder = KrtIrBuilderCreate();
    assert(builder);
    KrtIRFunction* empty = KrtIrFunctionCreate(builder, "main", NULL, 0, TOKEN_INT32);
    assert(empty && empty->entry_block == NULL);
    KrtIrSsaLowerPhis(empty, builder->arena);
    KrtIrSsaFullOptimize(empty);
    KrtIrBuilderDestroy(builder);
}

int main(void) {
    check_alloc_array_checked();
    check_pool_free_validation();
    check_param_table_destroy();
    check_optimizer_opt_all_and_stats();
    check_strength_reduction_copy();
    check_inline_untyped_imm();
    check_cse_untyped_imm();
    check_recursive_inline_continuation_branch();
    check_ssa_construct_and_debug_output();
    KrtMemorySafetyCleanup();
    puts("IR W4 core regression checks passed");
    return 0;
}
