#include "Compiler/Middle/Ir/Ir.h"
#include "Compiler/Middle/Ir/IrOptimizer.h"
#include "Compiler/Middle/Ir/IrParamTable.h"
#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>

static KrtIRFunction* create_function(KrtIRBuilder* builder, const char* name) {
    KrtIRParam parameter = {.name = "n", .type = TOKEN_INT32};
    KrtIRFunction* function = KrtIrFunctionCreate(builder, name, &parameter, 1, TOKEN_INT32);
    assert(function);
    KrtIrFunctionSetEntry(builder, function);
    assert(function->entry_block && builder->current_block == function->entry_block);
    return function;
}

static void check_call_indirect_parameters(void) {
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    KrtIRFunction* function = create_function(builder, "Indirect");
    KrtIRValue callee = {0};
    callee.type = KRT_IR_VALUE_FUNCTION;
    callee.data.function_name = "target";
    KrtSourceType parameter = {.token = TOKEN_INT64};
    KrtFunctionType signature = {.result = parameter, .parameters = &parameter, .parameter_count = -1};
    KrtIRValue args[1] = {KrtIrImm(builder, 0)};
    int before = function->entry_block->inst_count;
    assert(KrtIrCallIndirect(builder, callee, args, 0, &signature).type == KRT_IR_VALUE_VOID);
    assert(KrtIrCallIndirect(builder, callee, args, 1, &signature).type == KRT_IR_VALUE_VOID);
    signature.parameter_count = INT_MAX;
    assert(KrtIrCallIndirect(builder, callee, args, 0, &signature).type == KRT_IR_VALUE_VOID);
    assert(KrtIrCallIndirect(NULL, callee, args, 1, &signature).type == KRT_IR_VALUE_VOID);
    assert(function->entry_block->inst_count == before);
    assert(!function->has_calls);
    KrtIrBuilderDestroy(builder);
}

static void check_call_and_syscall_arguments(void) {
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    KrtIRFunction* function = create_function(builder, "Caller");
    KrtIRValue arg = KrtIrImm(builder, 1);
    KrtIRValue args[7];
    for (int i = 0; i < 7; i++) {
        args[i] = KrtIrImm(builder, i);
    }
    int before = function->entry_block->inst_count;
    assert(KrtIrCall(builder, "target", NULL, 1).type == KRT_IR_VALUE_VOID);
    assert(KrtIrCall(builder, "target", &arg, -1).type == KRT_IR_VALUE_VOID);
    assert(KrtIrCall(builder, NULL, &arg, 1).type == KRT_IR_VALUE_VOID);
    assert(KrtIrCall(NULL, "target", &arg, 1).type == KRT_IR_VALUE_VOID);
    assert(KrtIrSyscall(builder, KrtIrImm(builder, 1), NULL, 1).type == KRT_IR_VALUE_VOID);
    assert(KrtIrSyscall(builder, KrtIrImm(builder, 1), args, -1).type == KRT_IR_VALUE_VOID);
    assert(KrtIrSyscall(builder, KrtIrImm(builder, 1), args, 7).type == KRT_IR_VALUE_VOID);
    assert(function->entry_block->inst_count == before);

    KrtIRModule* saved_module = builder->module;
    builder->module = NULL;
    assert(KrtIrCall(builder, "target", &arg, 1).type == KRT_IR_VALUE_VOID);
    builder->module = saved_module;

    KrtIRValue syscall = KrtIrSyscall(builder, KrtIrImm(builder, 1), args, 2);
    assert(syscall.type == KRT_IR_VALUE_TEMP);
    KrtIRInst* call_inst = function->entry_block->last_inst;
    assert(call_inst && call_inst->opcode == KRT_IR_SYSCALL && call_inst->operand_count == 3);
    KrtIrBuilderDestroy(builder);
}

static void check_temp_counter_sequence(void) {
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    assert(KrtIrAdd(NULL, KrtIrInteger(1, TOKEN_INT32), KrtIrInteger(2, TOKEN_INT32)).type == KRT_IR_VALUE_VOID);
    create_function(builder, "Temps");
    int before = builder->temp_counter;
    KrtIRValue first = KrtIrAdd(builder, KrtIrImm(builder, 1), KrtIrImm(builder, 2));
    KrtIRValue second = KrtIrSub(builder, first, KrtIrImm(builder, 1));
    KrtIRValue third = KrtIrMul(builder, second, KrtIrImm(builder, 2));
    assert(first.type == KRT_IR_VALUE_TEMP && second.type == KRT_IR_VALUE_TEMP && third.type == KRT_IR_VALUE_TEMP);
    assert(first.data.index == before && second.data.index == before + 1 && third.data.index == before + 2);
    assert(builder->temp_counter == before + 3);

    KrtIRBasicBlock* saved_block = builder->current_block;
    builder->current_block = NULL;
    assert(KrtIrAdd(builder, first, second).type == KRT_IR_VALUE_VOID);
    assert(KrtIrCast(builder, first, TOKEN_UINT64).type == KRT_IR_VALUE_VOID);
    assert(builder->temp_counter == before + 3);
    builder->current_block = saved_block;
    KrtIrBuilderDestroy(builder);
}

static void check_function_set_entry_reuse(void) {
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    KrtIRFunction* function = create_function(builder, "Entry");
    KrtIRBasicBlock* entry = function->entry_block;
    KrtIRBasicBlock* second = KrtIrBlockCreate(builder, "second");
    assert(second && entry->next == second && second->next == NULL);
    KrtIrBlockSetCurrent(builder, second);
    KrtIrFunctionSetEntry(builder, function);
    assert(function->entry_block == entry && builder->current_block == entry);
    assert(entry->next == second && second->next == NULL);
    KrtIrFunctionSetEntry(builder, NULL);
    assert(builder->current_function == function && builder->current_block == entry);
    KrtIrBuilderDestroy(builder);
}

static void check_global_initial_bits(void) {
    assert(KrtIrGlobalInitialBits(NULL) == 0);
    KrtIRGlobal global = {0};
    assert(KrtIrGlobalInitialBits(&global) == 0);
    global.has_initializer = 1;
    global.type = TOKEN_FLOAT32;
    global.init_number = -0.0;
    KrtUInt128 bits = KrtIrGlobalInitialBits(&global);
    assert((unsigned int)(bits & 0xFFFFFFFFu) == 0x80000000u);
}

static void check_lazy_flush_batch(void) {
    KrtLazyAllocManager manager;
    KrtIrLazyInit(&manager);
    void* targets[3] = {NULL, NULL, NULL};
    for (int i = 0; i < 3; i++) {
        KrtIrLazyRecordAlloc(&manager, &targets[i], 16);
    }
    assert(KrtIrLazyPendingCount(&manager) == 3);
    KrtIrLazyFlushBatch(&manager, 2);
    assert(KrtIrLazyPendingCount(&manager) == 1);
    assert(manager.processed_count == 2);
    assert(manager.free_list != NULL);
    int allocated = (targets[0] != NULL) + (targets[1] != NULL) + (targets[2] != NULL);
    assert(allocated == 2);
    assert(KrtIrLazyHasPending(&manager));
    KrtIrLazyFlushBatch(&manager, 1);
    assert(KrtIrLazyPendingCount(&manager) == 0);
    assert(manager.processed_count == 3);
    assert(manager.pending == NULL);
    assert(!KrtIrLazyHasPending(&manager));
    assert(targets[0] && targets[1] && targets[2]);
    for (int i = 0; i < 3; i++) {
        KRT_FREE(targets[i]);
    }
    KrtIrLazyDestroy(&manager);
}

static void check_param_table_bucket_limits(void) {
    KrtIRMemoryArena* arena = KrtIrArenaCreate(256);
    assert(arena);
    assert(KrtIrParamTableCreate(NULL, 8) == NULL);
    assert(KrtIrParamTableCreate(arena, 0) == NULL);
    assert(KrtIrParamTableCreate(arena, -3) == NULL);
    assert(KrtIrParamTableCreate(arena, INT_MAX) == NULL);
    assert(KrtIrParamTableCreate(arena, (1 << 30) + 1) == NULL);
    KrtIRParamTable* table = KrtIrParamTableCreate(arena, 5);
    assert(table && table->bucket_count == 8);
    assert(KrtIrParamTableAdd(table, "x", TOKEN_INT32, 0));
    assert(KrtIrParamTableAdd(table, "y", TOKEN_INT64, 1));
    assert(!KrtIrParamTableAdd(table, "x", TOKEN_INT32, 2));
    assert(KrtIrParamTableCount(table) == 2);
    KrtIRParamNode* node = KrtIrParamTableFind(table, "y");
    assert(node && node->index == 1 && node->type == TOKEN_INT64);
    KrtIrArenaDestroy(arena);
}

static void check_constant_folding_semantics(void) {
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    KrtIRFunction* function = create_function(builder, "Fold");
    KrtIrDiv(builder, KrtIrImm(builder, 7), KrtIrImm(builder, 2));
    KrtIRInst* div_inst = function->entry_block->last_inst;
    assert(div_inst && div_inst->opcode == KRT_IR_DIV);
    KrtIrMod(builder, KrtIrImm(builder, 7), KrtIrImm(builder, 2));
    KrtIRInst* mod_inst = function->entry_block->last_inst;
    assert(mod_inst && mod_inst->opcode == KRT_IR_MOD);
    KrtIrLshift(builder, KrtIrImm(builder, 1), KrtIrImm(builder, 64));
    KrtIRInst* lshift_inst = function->entry_block->last_inst;
    assert(lshift_inst && lshift_inst->opcode == KRT_IR_LSHIFT);
    KrtIrRshift(builder, KrtIrInteger(~(KrtUInt128)0, TOKEN_INT32), KrtIrImm(builder, 32));
    KrtIRInst* rshift_inst = function->entry_block->last_inst;
    assert(rshift_inst && rshift_inst->opcode == KRT_IR_RSHIFT);
    KrtIrAnd(builder, KrtIrImm(builder, 6), KrtIrImm(builder, 3));
    KrtIRInst* and_inst = function->entry_block->last_inst;
    assert(and_inst && and_inst->opcode == KRT_IR_AND);
    KrtIrDiv(builder, KrtIrImm(builder, 5), KrtIrImm(builder, 2.5));
    KrtIRInst* fractional_inst = function->entry_block->last_inst;
    assert(fractional_inst && fractional_inst->opcode == KRT_IR_DIV);
    KrtIrDiv(builder, KrtIrImm(builder, 1), KrtIrImm(builder, 0));
    KrtIRInst* zero_inst = function->entry_block->last_inst;
    assert(zero_inst && zero_inst->opcode == KRT_IR_DIV);
    KrtIrAdd(builder, KrtIrImm(builder, HUGE_VAL), KrtIrImm(builder, 1));
    KrtIRInst* infinite_inst = function->entry_block->last_inst;
    assert(infinite_inst && infinite_inst->opcode == KRT_IR_ADD);
    KrtIrFloatBinary(builder, KRT_IR_FADD, KrtIrImmF(builder, 1.5), KrtIrImmF(builder, 2.25));
    KrtIRInst* float_add_inst = function->entry_block->last_inst;
    assert(float_add_inst && float_add_inst->opcode == KRT_IR_FADD);
    KrtIrCompare(builder, KRT_IR_FLT, KrtIrImmF(builder, 1.5), KrtIrImmF(builder, 2.25));
    KrtIRInst* float_lt_inst = function->entry_block->last_inst;
    assert(float_lt_inst && float_lt_inst->opcode == KRT_IR_FLT);

    assert(ir_optimize_constant_folding(builder->module, NULL));

    assert(div_inst->opcode == KRT_IR_IMM && div_inst->operand_count == 1);
    assert(div_inst->operands[0].type == KRT_IR_VALUE_INTEGER && div_inst->operands[0].data.integer == 3);
    assert(mod_inst->opcode == KRT_IR_IMM && mod_inst->operand_count == 1);
    assert(mod_inst->operands[0].type == KRT_IR_VALUE_INTEGER && mod_inst->operands[0].data.integer == 1);
    assert(lshift_inst->opcode == KRT_IR_IMM && lshift_inst->operands[0].data.integer == 0);
    assert(rshift_inst->opcode == KRT_IR_IMM && rshift_inst->operands[0].data.integer == ~(KrtUInt128)0);
    assert(and_inst->opcode == KRT_IR_IMM && and_inst->operands[0].type == KRT_IR_VALUE_INTEGER);
    assert(and_inst->operands[0].data.integer == 2);
    assert(fractional_inst->opcode == KRT_IR_DIV);
    assert(zero_inst->opcode == KRT_IR_DIV);
    assert(infinite_inst->opcode == KRT_IR_ADD);
    assert(float_add_inst->opcode == KRT_IR_IMM && float_add_inst->operand_count == 1);
    assert(float_add_inst->operands[0].type == KRT_IR_VALUE_IMM_F);
    assert(float_add_inst->operands[0].value_type == TOKEN_FLOAT64);
    assert(float_add_inst->operands[0].data.imm == 3.75);
    assert(float_add_inst->result.value_type == TOKEN_FLOAT64);
    assert(float_lt_inst->opcode == KRT_IR_IMM && float_lt_inst->operand_count == 1);
    assert(float_lt_inst->operands[0].type == KRT_IR_VALUE_INTEGER);
    assert(float_lt_inst->operands[0].value_type == TOKEN_BOOL);
    assert(float_lt_inst->operands[0].data.integer == 1);
    assert(float_lt_inst->result.value_type == TOKEN_BOOL);
    KrtIrBuilderDestroy(builder);
}

static void check_control_flow_constant_branch(void) {
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    KrtIRFunction* function = create_function(builder, "Branch");
    KrtIRBasicBlock* entry = function->entry_block;
    KrtIRBasicBlock* taken_target = KrtIrBlockCreate(builder, "taken");
    KrtIRBasicBlock* not_taken = KrtIrBlockCreate(builder, "not_taken");
    assert(taken_target && not_taken);
    KrtIrBlockSetCurrent(builder, entry);
    KrtIrBranch(builder, KrtIrImm(builder, 1), taken_target, not_taken);
    KrtIRInst* branch = entry->last_inst;
    assert(branch && branch->opcode == KRT_IR_BRANCH && branch->operand_count == 1);
    assert(entry->succ_count == 2 && entry->succs[0] == taken_target && entry->succs[1] == not_taken);
    assert(KrtIrBlockGetPredCount(taken_target) == 1 && KrtIrBlockGetPred(taken_target, 0) == entry);
    assert(KrtIrBlockGetPredCount(not_taken) == 1 && KrtIrBlockGetPred(not_taken, 0) == entry);

    KrtIRFunction* second = create_function(builder, "BranchInt");
    KrtIRBasicBlock* second_entry = second->entry_block;
    KrtIRBasicBlock* false_block = KrtIrBlockCreate(builder, "false_target");
    KrtIRBasicBlock* true_block = KrtIrBlockCreate(builder, "true_target");
    assert(false_block && true_block);
    KrtIrBlockSetCurrent(builder, second_entry);
    KrtIrBranch(builder, KrtIrInteger(0, TOKEN_INT64), true_block, false_block);
    KrtIRInst* second_branch = second_entry->last_inst;
    assert(second_branch && second_branch->opcode == KRT_IR_BRANCH && second_branch->operand_count == 1);
    assert(KrtIrBlockGetPredCount(true_block) == 1 && KrtIrBlockGetPredCount(false_block) == 1);

    assert(ir_optimize_control_flow(builder->module, NULL));

    assert(branch->opcode == KRT_IR_JUMP && branch->operand_count == 0);
    assert(entry->succ_count == 1 && entry->succs[0] == taken_target);
    assert(KrtIrBlockGetPredCount(taken_target) == 1);
    assert(KrtIrBlockGetPredCount(not_taken) == 0);
    assert(second_branch->opcode == KRT_IR_JUMP && second_branch->operand_count == 0);
    assert(second_entry->succ_count == 1 && second_entry->succs[0] == false_block);
    assert(KrtIrBlockGetPredCount(false_block) == 1);
    assert(KrtIrBlockGetPredCount(true_block) == 0);
    assert(!ir_optimize_control_flow(builder->module, NULL));
    KrtIrBuilderDestroy(builder);
}

int main(void) {
    check_call_indirect_parameters();
    check_call_and_syscall_arguments();
    check_temp_counter_sequence();
    check_function_set_entry_reuse();
    check_global_initial_bits();
    check_lazy_flush_batch();
    check_param_table_bucket_limits();
    check_constant_folding_semantics();
    check_control_flow_constant_branch();
    KrtMemorySafetyCleanup();
    puts("IR core regressions passed");
    return 0;
}
