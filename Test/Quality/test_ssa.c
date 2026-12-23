#include "Compiler/Middle/Ir/IrOptimizer.h"
#include "Compiler/Middle/Ir/IrSsa.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#ifdef KRT_TEST_ALLOC_WRAP
void* __real_KrtSafeRealloc(void* pointer, size_t size, const char* file, int line);
char* __real_KrtSafeStrdup(const char* text, const char* file, int line);
static int test_fail_realloc_after = -1;
static int test_fail_strdup_after = -1;

void* __wrap_KrtSafeRealloc(void* pointer, size_t size, const char* file, int line) {
    if (test_fail_realloc_after == 0) {
        test_fail_realloc_after = -1;
        return NULL;
    }
    if (test_fail_realloc_after > 0) {
        test_fail_realloc_after--;
    }
    return __real_KrtSafeRealloc(pointer, size, file, line);
}

char* __wrap_KrtSafeStrdup(const char* text, const char* file, int line) {
    if (test_fail_strdup_after == 0) {
        test_fail_strdup_after = -1;
        return NULL;
    }
    if (test_fail_strdup_after > 0) {
        test_fail_strdup_after--;
    }
    return __real_KrtSafeStrdup(text, file, line);
}
#endif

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

static int compare_prefix(const char* name, const char* prefix) {
    size_t length = strlen(prefix);
    return strncmp(name, prefix, length) == 0 ? 1 : 0;
}

static KrtIRInst* find_copy_to_var(KrtIRBasicBlock* block, const char* prefix) {
    for (int i = 0; i < block->inst_count; i++) {
        KrtIRInst* inst = block->insts[i];
        if (inst && inst->opcode == KRT_IR_COPY && inst->result.type == KRT_IR_VALUE_VAR && inst->result.data.name &&
            compare_prefix(inst->result.data.name, prefix)) {
            return inst;
        }
    }
    return NULL;
}

static int df_contains(KrtIRDominanceInfo* dom, int from, int to) {
    for (int i = 0; i < dom->df_count[from]; i++) {
        if (dom->df[from][i] == to) {
            return 1;
        }
    }
    return 0;
}

static void check_postorder(void) {
    size_t baseline = KrtMemoryGetBlockCount();
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    KrtIRFunction* func = create_function(builder, "Postorder", 1);
    KrtIRValue cond = KrtIrCompare(builder, KRT_IR_LT, KrtIrArg(builder, 0), KrtIrInteger(0, TOKEN_INT32));
    KrtIRBasicBlock* yes = KrtIrBlockCreate(builder, "yes");
    KrtIRBasicBlock* no = KrtIrBlockCreate(builder, "no");
    KrtIRBasicBlock* join = KrtIrBlockCreate(builder, "join");
    assert(yes && no && join);
    KrtIrBranch(builder, cond, yes, no);
    KrtIrBlockSetCurrent(builder, yes);
    KrtIrJump(builder, join);
    KrtIrBlockSetCurrent(builder, no);
    KrtIrJump(builder, join);
    KrtIrBlockSetCurrent(builder, join);
    KrtIrReturn(builder, KrtIrArg(builder, 0));

    int order[8];
    for (int i = 0; i < 8; i++) {
        order[i] = -777;
    }
    int count = KrtIrComputePostorder(func, order, 8);
    assert(count == 4);
    int position[4] = {-1, -1, -1, -1};
    for (int i = 0; i < count; i++) {
        assert(order[i] >= 0 && order[i] < 4);
        position[order[i]] = i;
    }
    assert(position[0] == 3);
    assert(position[3] < position[1] && position[3] < position[2]);
    assert(position[1] < position[0] && position[2] < position[0]);

    int partial[4] = {-777, -777, 999, 999};
    assert(KrtIrComputePostorder(func, partial, 2) == 2);
    assert(partial[2] == 999 && partial[3] == 999);
    int one[2] = {-1, 42};
    assert(KrtIrComputePostorder(func, one, 1) == 1);
    assert(one[1] == 42);
    assert(KrtIrComputePostorder(NULL, order, 8) == 0);
    assert(KrtIrComputePostorder(func, NULL, 8) == 0);
    assert(KrtIrComputePostorder(func, order, 0) == 0);

    KrtIRFunction* empty = KrtIrFunctionCreate(builder, "Empty", NULL, 0, TOKEN_INT32);
    assert(empty && empty->entry_block == NULL);
    assert(KrtIrComputePostorder(empty, order, 8) == 0);

    KrtIrBuilderDestroy(builder);
    assert(KrtMemoryGetBlockCount() == baseline);
}

static void check_dominance_loops(void) {
    size_t baseline = KrtMemoryGetBlockCount();
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    KrtIRFunction* func = create_function(builder, "Dominance", 1);
    KrtIRBasicBlock* entry = func->entry_block;
    KrtIRBasicBlock* header = KrtIrBlockCreate(builder, "header");
    KrtIRBasicBlock* body = KrtIrBlockCreate(builder, "body");
    KrtIRBasicBlock* exit = KrtIrBlockCreate(builder, "exit");
    assert(header && body && exit);

    KrtIrJump(builder, header);
    KrtIrBlockSetCurrent(builder, header);
    KrtIRValue cond = KrtIrCompare(builder, KRT_IR_LT, KrtIrArg(builder, 0), KrtIrInteger(0, TOKEN_INT32));
    KrtIrBranch(builder, cond, body, exit);
    KrtIrBlockSetCurrent(builder, body);
    KrtIrJump(builder, header);
    KrtIrBlockSetCurrent(builder, exit);
    KrtIrReturn(builder, KrtIrArg(builder, 0));

    KrtIRDominanceInfo* dom = KrtIrComputeDominance(func, builder->arena);
    assert(dom && dom->block_count == 4);
    assert(KrtIrSsaDominates(dom, 0, 0));
    assert(KrtIrSsaDominates(dom, 0, 1) && KrtIrSsaDominates(dom, 0, 2) && KrtIrSsaDominates(dom, 0, 3));
    assert(KrtIrSsaDominates(dom, 1, 2) && KrtIrSsaDominates(dom, 1, 3));
    assert(!KrtIrSsaDominates(dom, 2, 1) && !KrtIrSsaDominates(dom, 2, 0));
    assert(dom->idom[0] == -1);
    assert(dom->idom[1] == 0);
    assert(dom->idom[2] == 1);
    assert(dom->idom[3] == 1);
    assert(df_contains(dom, 2, 1));
    assert(!df_contains(dom, 0, 1));
    assert(!df_contains(dom, 0, 2));
    (void)entry;

    KrtIrBuilderDestroy(builder);
    assert(KrtMemoryGetBlockCount() == baseline);
}

static void check_phi_nested_df(void) {
    size_t baseline = KrtMemoryGetBlockCount();
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    KrtIRFunction* func = create_function(builder, "PhiNested", 1);
    KrtIRBasicBlock* entry = func->entry_block;
    KrtIRBasicBlock* outer_header = KrtIrBlockCreate(builder, "outer_header");
    KrtIRBasicBlock* outer_body = KrtIrBlockCreate(builder, "outer_body");
    KrtIRBasicBlock* inner_header = KrtIrBlockCreate(builder, "inner_header");
    KrtIRBasicBlock* inner_body = KrtIrBlockCreate(builder, "inner_body");
    KrtIRBasicBlock* inner_exit = KrtIrBlockCreate(builder, "inner_exit");
    KrtIRBasicBlock* outer_exit = KrtIrBlockCreate(builder, "outer_exit");
    KrtIRBasicBlock* end = KrtIrBlockCreate(builder, "end");
    assert(outer_header && outer_body && inner_header && inner_body && inner_exit && outer_exit && end);

    KrtIrBlockSetCurrent(builder, entry);
    KrtIrJump(builder, outer_header);
    KrtIrBlockSetCurrent(builder, outer_header);
    KrtIRValue cond = KrtIrCompare(builder, KRT_IR_LT, KrtIrArg(builder, 0), KrtIrInteger(0, TOKEN_INT32));
    KrtIrBranch(builder, cond, outer_body, outer_exit);
    KrtIrBlockSetCurrent(builder, outer_body);
    KrtIrJump(builder, inner_header);
    KrtIrBlockSetCurrent(builder, inner_header);
    KrtIRValue cond2 = KrtIrCompare(builder, KRT_IR_LT, KrtIrArg(builder, 0), KrtIrInteger(1, TOKEN_INT32));
    KrtIrBranch(builder, cond2, inner_body, inner_exit);
    KrtIrBlockSetCurrent(builder, inner_body);
    KrtIrStore(builder, "x", KrtIrImm(builder, 1));
    KrtIrJump(builder, inner_header);
    KrtIrBlockSetCurrent(builder, inner_exit);
    KrtIrJump(builder, outer_header);
    KrtIrBlockSetCurrent(builder, outer_exit);
    KrtIrJump(builder, end);
    KrtIrBlockSetCurrent(builder, end);
    KrtIrReturn(builder, KrtIrArg(builder, 0));

    KrtIRSSABuilder* ssa = KrtIrSsaBuilderCreate(builder);
    assert(ssa);
    KrtIrSsaInsertPhis(ssa, func);
    KrtIRPhi* inner_phi = KrtIrPhiFind(inner_header, "x");
    KrtIRPhi* outer_phi = KrtIrPhiFind(outer_header, "x");
    assert(inner_phi && inner_phi->pred_count == 2);
    assert(outer_phi && outer_phi->pred_count == 2);
    assert(!KrtIrPhiFind(inner_body, "x"));
    assert(!KrtIrPhiFind(outer_body, "x"));
    assert(!KrtIrPhiFind(inner_exit, "x"));
    assert(!KrtIrPhiFind(outer_exit, "x"));
    assert(!KrtIrPhiFind(end, "x"));
    for (int i = 0; i < inner_phi->pred_count; i++) {
        assert(inner_phi->values[i].type == KRT_IR_VALUE_VOID);
    }
    KrtIrSsaBuilderDestroy(ssa);
    KrtIrBuilderDestroy(builder);
    assert(KrtMemoryGetBlockCount() == baseline);
}

static void check_phi_foreign_predecessor(void) {
    size_t baseline = KrtMemoryGetBlockCount();
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    KrtIRFunction* func = create_function(builder, "PhiForeign", 1);
    KrtIRBasicBlock* then = KrtIrBlockCreate(builder, "then");
    KrtIRBasicBlock* other = KrtIrBlockCreate(builder, "other");
    KrtIRBasicBlock* join = KrtIrBlockCreate(builder, "join");
    assert(then && other && join);

    KrtIRFunction* saved_function = builder->current_function;
    KrtIRBasicBlock* saved_block = builder->current_block;
    KrtIRFunction* foreign_func = create_function(builder, "ForeignFunc", 1);
    KrtIRBasicBlock* foreign_block = foreign_func->entry_block;
    builder->current_function = saved_function;
    builder->current_block = saved_block;

    KrtIRValue cond = KrtIrCompare(builder, KRT_IR_LT, KrtIrArg(builder, 0), KrtIrInteger(0, TOKEN_INT32));
    KrtIrBranch(builder, cond, then, other);
    KrtIrBlockSetCurrent(builder, then);
    KrtIrStore(builder, "x", KrtIrImm(builder, 1));
    KrtIrJump(builder, join);
    KrtIrBlockSetCurrent(builder, other);
    KrtIrJump(builder, join);
    KrtIrBlockSetCurrent(builder, join);
    KrtIrReturn(builder, KrtIrArg(builder, 0));
    KrtIrBlockAddPred(builder, join, foreign_block);

    KrtIRSSABuilder* ssa = KrtIrSsaBuilderCreate(builder);
    assert(ssa);
    KrtIrSsaInsertPhis(ssa, func);
    KrtIRPhi* phi = KrtIrPhiFind(join, "x");
    assert(phi && phi->pred_count == 3);
    for (int i = 0; i < phi->pred_count; i++) {
        assert(phi->values[i].type == KRT_IR_VALUE_VOID);
    }
    KrtIrSsaBuilderDestroy(ssa);
    KrtIrBuilderDestroy(builder);
    assert(KrtMemoryGetBlockCount() == baseline);
}

static void check_large_block_ids(void) {
    size_t baseline = KrtMemoryGetBlockCount();
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    KrtIRFunction* func = create_function(builder, "LargeIds", 1);
    KrtIRBasicBlock* entry = func->entry_block;
    builder->block_id_counter = 100000;
    KrtIRBasicBlock* then = KrtIrBlockCreate(builder, "then");
    KrtIRBasicBlock* other = KrtIrBlockCreate(builder, "other");
    KrtIRBasicBlock* join = KrtIrBlockCreate(builder, "join");
    assert(then && other && join);

    KrtIRValue cond = KrtIrCompare(builder, KRT_IR_LT, KrtIrArg(builder, 0), KrtIrInteger(0, TOKEN_INT32));
    KrtIrStore(builder, "x", KrtIrImm(builder, 1));
    KrtIrBranch(builder, cond, then, other);
    KrtIrBlockSetCurrent(builder, then);
    KrtIrStore(builder, "x", KrtIrImm(builder, 2));
    KrtIrJump(builder, join);
    KrtIrBlockSetCurrent(builder, other);
    KrtIrStore(builder, "y", KrtIrLoad(builder, "x"));
    KrtIrJump(builder, join);
    KrtIrBlockSetCurrent(builder, join);
    KrtIrReturn(builder, KrtIrArg(builder, 0));

    KrtIRDominanceInfo* dom = KrtIrComputeDominance(func, builder->arena);
    assert(dom && dom->block_count == 4);
    assert(KrtIrSsaDominates(dom, 0, 3));
    assert(dom->idom[3] == 0);
    KrtIRSSABuilder* ssa = KrtIrSsaBuilderCreate(builder);
    assert(ssa);
    KrtIrSsaConstruct(ssa, func);
    KrtIrSsaBuilderDestroy(ssa);
    assert(KrtIrSsaHasNoStore(func));
    (void)entry;
    KrtIrBuilderDestroy(builder);
    assert(KrtMemoryGetBlockCount() == baseline);
}

static void check_ssa_renaming_scope(void) {
    size_t baseline = KrtMemoryGetBlockCount();
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    KrtIRFunction* func = create_function(builder, "RenameScope", 1);
    KrtIRBasicBlock* entry = func->entry_block;
    KrtIRBasicBlock* then = KrtIrBlockCreate(builder, "then");
    KrtIRBasicBlock* other = KrtIrBlockCreate(builder, "else");
    KrtIRBasicBlock* join = KrtIrBlockCreate(builder, "join");
    assert(then && other && join);

    KrtIrStore(builder, "x", KrtIrImm(builder, 1));
    KrtIRValue cond = KrtIrCompare(builder, KRT_IR_LT, KrtIrArg(builder, 0), KrtIrInteger(0, TOKEN_INT32));
    KrtIrBranch(builder, cond, then, other);
    KrtIrBlockSetCurrent(builder, then);
    KrtIrStore(builder, "x", KrtIrImm(builder, 2));
    KrtIrJump(builder, join);
    KrtIrBlockSetCurrent(builder, other);
    KrtIrStore(builder, "y", KrtIrLoad(builder, "x"));
    KrtIrJump(builder, join);
    KrtIrBlockSetCurrent(builder, join);
    KrtIrReturn(builder, KrtIrLoad(builder, "x"));

    KrtIRSSABuilder* ssa = KrtIrSsaBuilderCreate(builder);
    assert(ssa);
    KrtIrSsaConstruct(ssa, func);

    KrtIRInst* entry_store = find_copy_to_var(entry, "x_");
    KrtIRInst* then_store = find_copy_to_var(then, "x_");
    KrtIRInst* else_store = find_copy_to_var(other, "y_");
    assert(entry_store && then_store && else_store);
    assert(strcmp(entry_store->result.data.name, then_store->result.data.name) != 0);
    assert(else_store->operand_count >= 1);
    assert(else_store->operands[0].type == KRT_IR_VALUE_VAR);
    assert(strcmp(else_store->operands[0].data.name, entry_store->result.data.name) == 0);

    KrtIRPhi* phi = KrtIrPhiFind(join, "x");
    assert(phi && phi->inst && phi->inst->result.type == KRT_IR_VALUE_VAR);
    assert(phi->pred_count == 2 && join->pred_count == 2);
    const char* then_value = NULL;
    const char* else_value = NULL;
    for (int p = 0; p < join->pred_count; p++) {
        if (join->preds[p] == then) {
            then_value = phi->values[p].data.name;
        } else if (join->preds[p] == other) {
            else_value = phi->values[p].data.name;
        }
    }
    assert(then_value && else_value);
    assert(strcmp(then_value, then_store->result.data.name) == 0);
    assert(strcmp(else_value, entry_store->result.data.name) == 0);
    assert(phi->values[0].type == KRT_IR_VALUE_VAR || phi->values[1].type == KRT_IR_VALUE_VAR);

    KrtIRInst* ret = join->last_inst;
    assert(ret && ret->opcode == KRT_IR_RETURN && ret->operand_count == 1);
    int join_var_uses = 0;
    for (int i = 0; i < join->inst_count; i++) {
        KrtIRInst* inst = join->insts[i];
        if (!inst) {
            continue;
        }
        for (int j = 0; j < inst->operand_count; j++) {
            if (inst->operands[j].type == KRT_IR_VALUE_VAR && inst->operands[j].data.name) {
                assert(strcmp(inst->operands[j].data.name, phi->inst->result.data.name) == 0);
                join_var_uses++;
            }
        }
    }
    assert(join_var_uses == 1);
    assert(KrtIrSsaHasNoStore(func));

    KrtIrSsaBuilderDestroy(ssa);
    KrtIrBuilderDestroy(builder);
    assert(KrtMemoryGetBlockCount() == baseline);
}

static void check_ssa_renaming_loop(void) {
    size_t baseline = KrtMemoryGetBlockCount();
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    KrtIRFunction* func = create_function(builder, "RenameLoop", 1);
    KrtIRBasicBlock* entry = func->entry_block;
    KrtIRBasicBlock* header = KrtIrBlockCreate(builder, "header");
    KrtIRBasicBlock* body = KrtIrBlockCreate(builder, "body");
    KrtIRBasicBlock* exit = KrtIrBlockCreate(builder, "exit");
    assert(header && body && exit);

    KrtIrStore(builder, "x", KrtIrImm(builder, 0));
    KrtIrJump(builder, header);
    KrtIrBlockSetCurrent(builder, header);
    KrtIRValue cond = KrtIrCompare(builder, KRT_IR_LT, KrtIrLoad(builder, "x"), KrtIrInteger(10, TOKEN_INT32));
    KrtIrBranch(builder, cond, body, exit);
    KrtIrBlockSetCurrent(builder, body);
    KrtIrStore(builder, "x", KrtIrAdd(builder, KrtIrLoad(builder, "x"), KrtIrInteger(1, TOKEN_INT32)));
    KrtIrJump(builder, header);
    KrtIrBlockSetCurrent(builder, exit);
    KrtIrReturn(builder, KrtIrLoad(builder, "x"));

    KrtIRSSABuilder* ssa = KrtIrSsaBuilderCreate(builder);
    assert(ssa);
    KrtIrSsaConstruct(ssa, func);

    KrtIRInst* entry_store = find_copy_to_var(entry, "x_");
    KrtIRInst* body_store = find_copy_to_var(body, "x_");
    KrtIRPhi* phi = KrtIrPhiFind(header, "x");
    assert(entry_store && body_store && phi && phi->inst);
    assert(strcmp(entry_store->result.data.name, body_store->result.data.name) != 0);
    int entry_pred = -1;
    int body_pred = -1;
    for (int p = 0; p < header->pred_count; p++) {
        if (header->preds[p] == entry) {
            entry_pred = p;
        } else if (header->preds[p] == body) {
            body_pred = p;
        }
    }
    assert(entry_pred >= 0 && body_pred >= 0);
    assert(phi->values[entry_pred].type == KRT_IR_VALUE_VAR);
    assert(strcmp(phi->values[entry_pred].data.name, entry_store->result.data.name) == 0);
    assert(phi->values[body_pred].type == KRT_IR_VALUE_VAR);
    assert(strcmp(phi->values[body_pred].data.name, body_store->result.data.name) == 0);

    int body_var_uses = 0;
    for (int i = 0; i < body->inst_count; i++) {
        KrtIRInst* inst = body->insts[i];
        if (!inst) {
            continue;
        }
        for (int j = 0; j < inst->operand_count; j++) {
            if (inst->operands[j].type == KRT_IR_VALUE_VAR && inst->operands[j].data.name) {
                assert(strcmp(inst->operands[j].data.name, phi->inst->result.data.name) == 0);
                body_var_uses++;
            }
        }
    }
    assert(body_var_uses == 1);

    int exit_var_uses = 0;
    for (int i = 0; i < exit->inst_count; i++) {
        KrtIRInst* inst = exit->insts[i];
        if (!inst) {
            continue;
        }
        for (int j = 0; j < inst->operand_count; j++) {
            if (inst->operands[j].type == KRT_IR_VALUE_VAR && inst->operands[j].data.name) {
                assert(strcmp(inst->operands[j].data.name, phi->inst->result.data.name) == 0);
                exit_var_uses++;
            }
        }
    }
    assert(exit_var_uses == 1);
    assert(KrtIrSsaHasNoStore(func));

    KrtIrSsaBuilderDestroy(ssa);
    KrtIrBuilderDestroy(builder);
    assert(KrtMemoryGetBlockCount() == baseline);
}

static void check_lower_phis_realloc_failure(void) {
    size_t baseline = KrtMemoryGetBlockCount();
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    KrtIRFunction* func = create_function(builder, "LowerPhis", 1);
    KrtIRBasicBlock* pred = func->entry_block;
    KrtIRBasicBlock* phi_block = KrtIrBlockCreate(builder, "phi_block");
    assert(phi_block);

    for (int i = 0; i < 31; i++) {
        KrtIrNop(builder);
    }
    KrtIrJump(builder, phi_block);
    assert(pred->inst_count == 32);
    assert(pred->inst_capacity == 32);

    KrtIrBlockSetCurrent(builder, phi_block);
    KrtIrReturn(builder, KrtIrArg(builder, 0));

    KrtIRPhi* phi = KrtIrPhiCreate(builder->arena, "v", NULL, 1, phi_block);
    assert(phi);
    phi->blocks[0] = pred;
    phi->values[0] = KrtIrImm(builder, 5);
    phi->inst = (KrtIRInst*)KrtIrArenaAlloc(builder->arena, sizeof(KrtIRInst));
    assert(phi->inst);
    memset(phi->inst, 0, sizeof(KrtIRInst));
    phi->inst->opcode = KRT_IR_NOP;
    phi->inst->result.type = KRT_IR_VALUE_TEMP;
    phi->inst->result.data.index = 77;
    KrtIrBlockAddPhi(phi_block, phi);

#ifdef KRT_TEST_ALLOC_WRAP
    test_fail_realloc_after = 0;
    KrtIrSsaLowerPhis(func, builder->arena);
    assert(pred->inst_count == 32);
    assert(pred->inst_capacity == 32);
    assert(pred->last_inst && pred->last_inst->opcode == KRT_IR_JUMP);
#endif
    KrtIrSsaLowerPhis(func, builder->arena);
    assert(pred->inst_count == 33);
    assert(pred->inst_capacity >= 64);
    assert(pred->insts[31]->opcode == KRT_IR_COPY);
    assert(pred->insts[32]->opcode == KRT_IR_JUMP);
    assert(pred->first_inst == pred->insts[0]);
    assert(pred->last_inst == pred->insts[32]);
    int linked = 0;
    for (KrtIRInst* inst = pred->first_inst; inst; inst = inst->next) {
        assert(linked < pred->inst_count && pred->insts[linked] == inst);
        linked++;
    }
    assert(linked == pred->inst_count);

    KrtIRInst* move_inst = pred->insts[31];
    KrtIRInst* previous = pred->insts[30];
    KrtIRInst* terminator = pred->insts[32];
    previous->next = terminator;
    terminator->next = NULL;
    pred->last_inst = terminator;
    pred->inst_count = 32;
    (void)move_inst;

    KrtIrBuilderDestroy(builder);
    assert(KrtMemoryGetBlockCount() == baseline);
}

static void check_merge_blocks(void) {
    size_t baseline = KrtMemoryGetBlockCount();
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    KrtIRFunction* func = create_function(builder, "MergeBlocks", 1);
    KrtIRBasicBlock* first = func->entry_block;
    KrtIRBasicBlock* second = KrtIrBlockCreate(builder, "second");
    KrtIRBasicBlock* left = KrtIrBlockCreate(builder, "left");
    KrtIRBasicBlock* right = KrtIrBlockCreate(builder, "right");
    KrtIRBasicBlock* finish = KrtIrBlockCreate(builder, "finish");
    assert(second && left && right && finish);

    KrtIRValue arg = KrtIrArg(builder, 0);
    KrtIRValue base = KrtIrAdd(builder, arg, KrtIrInteger(1, TOKEN_INT32));
    KrtIrJump(builder, second);
    KrtIrBlockSetCurrent(builder, second);
    KrtIRValue cond = KrtIrCompare(builder, KRT_IR_LT, base, KrtIrInteger(0, TOKEN_INT32));
    KrtIrBranch(builder, cond, left, right);
    KrtIrBlockSetCurrent(builder, left);
    KrtIrStore(builder, "v", KrtIrAdd(builder, base, KrtIrInteger(2, TOKEN_INT32)));
    KrtIrJump(builder, finish);
    KrtIrBlockSetCurrent(builder, right);
    KrtIrStore(builder, "w", KrtIrAdd(builder, base, KrtIrInteger(3, TOKEN_INT32)));
    KrtIrJump(builder, finish);
    KrtIrBlockSetCurrent(builder, finish);
    KrtIrReturn(builder, arg);
    func->exit_block = second;
    first->succ_capacity = 1;

    KrtIrSsaFullOptimize(func);

    assert(func->entry_block == first);
    assert(first->next == left);
    assert(left->next == right);
    assert(right->next == finish);
    assert(finish->next == NULL);
    assert(func->exit_block == first);
    assert(first->label && strcmp(first->label, "entry") == 0);
    assert(first->inst_count == 3);
    assert(first->insts[0]->opcode == KRT_IR_ADD);
    assert(first->insts[1]->opcode == KRT_IR_LT);
    assert(first->insts[2]->opcode == KRT_IR_BRANCH);
    assert(first->first_inst == first->insts[0]);
    assert(first->last_inst == first->insts[2]);
    assert(first->first_inst->next == first->insts[1]);
    assert(first->insts[1]->next == first->last_inst);
    assert(first->last_inst->next == NULL);
    assert(first->succ_count == 2);
    assert(first->succs[0] == left && first->succs[1] == right);
    assert(left->pred_count == 1 && left->preds[0] == first);
    assert(right->pred_count == 1 && right->preds[0] == first);

    KrtIrBuilderDestroy(builder);
    assert(KrtMemoryGetBlockCount() == baseline);
}

static void check_optimizer_copy_propagation(void) {
    size_t baseline = KrtMemoryGetBlockCount();
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);

    KrtIRFunction* arg_func = create_function(builder, "CopyArg", 2);
    KrtIRValue arg1 = KrtIrArg(builder, 1);
    KrtIRValue copied = KrtIrMul(builder, arg1, KrtIrImm(builder, 1));
    KrtIRValue use_val = KrtIrAdd(builder, copied, KrtIrInteger(2, TOKEN_INT32));
    KrtIRInst* arg_add = arg_func->entry_block->last_inst;
    assert(arg_add && arg_add->opcode == KRT_IR_ADD);
    KrtIrReturn(builder, use_val);

    KrtIRFunction* imm_func = create_function(builder, "CopyImm", 1);
    KrtIRValue temp = KrtIrAdd(builder, KrtIrArg(builder, 0), KrtIrImm(builder, 5));
    KrtIRInst* imm_copy = imm_func->entry_block->last_inst;
    assert(imm_copy && imm_copy->opcode == KRT_IR_ADD);
    imm_copy->opcode = KRT_IR_COPY;
    imm_copy->operand_count = 1;
    KrtIRValue imm_source = KrtIrImm(builder, 2.5);
    imm_source.value_type = TOKEN_FLOAT64;
    imm_copy->operands[0] = imm_source;
    KrtIRValue imm_use = KrtIrAdd(builder, temp, KrtIrInteger(1, TOKEN_INT32));
    KrtIRInst* imm_add = imm_func->entry_block->last_inst;
    assert(imm_add && imm_add->opcode == KRT_IR_ADD);
    KrtIrReturn(builder, imm_use);

    KrtIRFunction* temp_func = create_function(builder, "CopyTemp", 1);
    KrtIRValue source_temp = KrtIrAdd(builder, KrtIrArg(builder, 0), KrtIrInteger(1, TOKEN_INT32));
    KrtIRValue dest_temp = KrtIrAdd(builder, source_temp, KrtIrInteger(1, TOKEN_INT32));
    KrtIRInst* temp_copy = temp_func->entry_block->last_inst;
    assert(temp_copy && temp_copy->opcode == KRT_IR_ADD);
    temp_copy->opcode = KRT_IR_COPY;
    temp_copy->operand_count = 1;
    temp_copy->operands[0] = source_temp;
    KrtIRValue temp_use = KrtIrAdd(builder, dest_temp, KrtIrInteger(1, TOKEN_INT32));
    KrtIRInst* temp_add = temp_func->entry_block->last_inst;
    assert(temp_add && temp_add->opcode == KRT_IR_ADD);
    KrtIrReturn(builder, temp_use);

    assert(ir_optimize_strength_reduction(builder->module, NULL));
    assert(ir_optimize_copy_propagation(builder->module, NULL));

    assert(arg_add->opcode == KRT_IR_ADD);
    assert(arg_add->operand_count == 2);
    assert(arg_add->operands[0].type == KRT_IR_VALUE_ARG);
    assert(arg_add->operands[0].data.index == 1);

    assert(imm_add->opcode == KRT_IR_ADD);
    assert(imm_add->operands[0].type == KRT_IR_VALUE_IMM);
    assert(imm_add->operands[0].data.imm == 2.5);
    assert(imm_add->operands[0].value_type == TOKEN_FLOAT64);

    assert(temp_add->opcode == KRT_IR_ADD);
    assert(temp_add->operands[0].type == KRT_IR_VALUE_TEMP);
    assert(temp_add->operands[0].data.index == source_temp.data.index);

    KrtIrBuilderDestroy(builder);
    assert(KrtMemoryGetBlockCount() == baseline);
}

static void check_optimizer_cse(void) {
    size_t baseline = KrtMemoryGetBlockCount();
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);

    KrtIRFunction* func = create_function(builder, "CseBlocks", 1);
    KrtIRBasicBlock* entry = func->entry_block;
    KrtIrAdd(builder, KrtIrArg(builder, 0), KrtIrInteger(1, TOKEN_INT32));
    KrtIRBasicBlock* second = KrtIrBlockCreate(builder, "second");
    assert(second);
    KrtIrJump(builder, second);
    KrtIrBlockSetCurrent(builder, second);
    KrtIRValue block_add = KrtIrAdd(builder, KrtIrArg(builder, 0), KrtIrInteger(1, TOKEN_INT32));
    KrtIrReturn(builder, block_add);

    KrtIRFunction* var_func = create_function(builder, "CseVar", 1);
    KrtIRBasicBlock* var_block = var_func->entry_block;
    KrtIrStore(builder, "x", KrtIrImm(builder, 1));
    KrtIrAdd(builder, KrtIrLoad(builder, "x"), KrtIrInteger(1, TOKEN_INT32));
    KrtIrStore(builder, "x", KrtIrImm(builder, 2));
    KrtIRValue var_add = KrtIrAdd(builder, KrtIrLoad(builder, "x"), KrtIrInteger(1, TOKEN_INT32));
    KrtIrReturn(builder, var_add);

    KrtIRFunction* temp_func = create_function(builder, "CseTemp", 1);
    KrtIRBasicBlock* temp_block = temp_func->entry_block;
    KrtIRValue shared = KrtIrAdd(builder, KrtIrArg(builder, 0), KrtIrInteger(1, TOKEN_INT32));
    KrtIRValue first = KrtIrMul(builder, shared, KrtIrInteger(3, TOKEN_INT32));
    KrtIRInst* first_inst = temp_block->last_inst;
    assert(first_inst && first_inst->opcode == KRT_IR_MUL);
    first_inst->result.value_type = TOKEN_FLOAT64;
    KrtIRValue second_value = KrtIrMul(builder, shared, KrtIrInteger(3, TOKEN_INT32));
    KrtIRInst* second_inst = temp_block->last_inst;
    assert(second_inst && second_inst->opcode == KRT_IR_MUL);
    KrtIrReturn(builder, second_value);
    (void)first;

    assert(ir_optimize_common_subexpression_elimination(builder->module, NULL));

    assert(second->first_inst && second->first_inst->opcode == KRT_IR_ADD);
    int var_adds = 0;
    for (int i = 0; i < var_block->inst_count; i++) {
        KrtIRInst* inst = var_block->insts[i];
        if (inst && inst->opcode == KRT_IR_ADD) {
            var_adds++;
        }
    }
    assert(var_adds == 2);
    KrtIRInst* second_multiply = second_inst;
    assert(second_multiply->opcode == KRT_IR_COPY);
    assert(second_multiply->operand_count == 1);
    assert(second_multiply->operands[0].type == KRT_IR_VALUE_TEMP);
    assert(second_multiply->operands[0].data.index == first.data.index);
    assert(second_multiply->operands[0].value_type == TOKEN_FLOAT64);
    (void)entry;

    KrtIrBuilderDestroy(builder);
    assert(KrtMemoryGetBlockCount() == baseline);
}

static void check_optimizer_strength_reduction(void) {
    size_t baseline = KrtMemoryGetBlockCount();
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    KrtIRFunction* func = create_function(builder, "StrengthImm", 1);
    KrtIRBasicBlock* block = func->entry_block;

    KrtIRValue arg = KrtIrArg(builder, 0);
    KrtIRValue mul = KrtIrMul(builder, arg, KrtIrImm(builder, 0));
    (void)mul;
    KrtIRInst* mul_inst = block->last_inst;
    assert(mul_inst && mul_inst->opcode == KRT_IR_MUL);
    mul_inst->result.value_type = TOKEN_INT64;
    mul_inst->operands[0].type = KRT_IR_VALUE_INTEGER;
    mul_inst->operands[0].value_type = TOKEN_INT128;
    mul_inst->operands[0].data.integer = ((KrtUInt128)0x1234 << 64) | 0x5678;

    KrtIRValue base = KrtIrAdd(builder, arg, KrtIrInteger(1, TOKEN_INT32));
    KrtIRValue power = KrtIrAdd(builder, base, KrtIrImm(builder, 0));
    (void)power;
    KrtIRInst* pow_inst = block->last_inst;
    assert(pow_inst && pow_inst->opcode == KRT_IR_ADD);
    pow_inst->opcode = KRT_IR_POW;
    pow_inst->result.value_type = TOKEN_FLOAT32;

    assert(ir_optimize_strength_reduction(builder->module, NULL));

    assert(mul_inst->opcode == KRT_IR_IMM && mul_inst->operand_count == 1);
    assert(mul_inst->operands[0].type == KRT_IR_VALUE_IMM);
    assert(mul_inst->operands[0].value_type == TOKEN_INT64);
    assert(mul_inst->operands[0].data.imm == 0.0);
    const unsigned char* mul_bytes = (const unsigned char*)&mul_inst->operands[0].data;
    for (int i = 8; i < 16; i++) {
        assert(mul_bytes[i] == 0);
    }

    assert(pow_inst->opcode == KRT_IR_IMM && pow_inst->operand_count == 1);
    assert(pow_inst->operands[0].type == KRT_IR_VALUE_IMM);
    assert(pow_inst->operands[0].value_type == TOKEN_FLOAT32);
    assert(pow_inst->operands[0].data.imm == 1.0);
    const unsigned char* pow_bytes = (const unsigned char*)&pow_inst->operands[0].data;
    for (int i = 8; i < 16; i++) {
        assert(pow_bytes[i] == 0);
    }

    KrtIrBuilderDestroy(builder);
    assert(KrtMemoryGetBlockCount() == baseline);
}

static void check_collect_vars(void) {
    size_t baseline = KrtMemoryGetBlockCount();
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    KrtIRFunction* func = create_function(builder, "CollectVars", 1);
    char name[32];
    for (int i = 0; i < 20; i++) {
        snprintf(name, sizeof(name), "var%d", i);
        KrtIrStore(builder, name, KrtIrImm(builder, i));
    }
    KrtIrStore(builder, "var0", KrtIrImm(builder, 99));
    int count = 0;
    char** vars = KrtIrSsaCollectVars(builder->arena, func, &count);
    assert(count == 20);
    assert(vars != NULL);
    for (int i = 0; i < count; i++) {
        assert(vars[i] != NULL);
        KRT_FREE(vars[i]);
    }
    KRT_FREE(vars);

#ifdef KRT_TEST_ALLOC_WRAP
    KrtIRFunction* fail_func = create_function(builder, "CollectVarsFail", 1);
    KrtIrStore(builder, "alpha", KrtIrImm(builder, 1));
    KrtIrStore(builder, "beta", KrtIrImm(builder, 2));

    test_fail_realloc_after = 0;
    test_fail_strdup_after = -1;
    count = 0;
    vars = KrtIrSsaCollectVars(builder->arena, fail_func, &count);
    assert(count == 1 && vars && vars[0] && strcmp(vars[0], "beta") == 0);
    for (int i = 0; i < count; i++) {
        KRT_FREE(vars[i]);
    }
    KRT_FREE(vars);

    test_fail_realloc_after = -1;
    test_fail_strdup_after = 0;
    count = 0;
    vars = KrtIrSsaCollectVars(builder->arena, fail_func, &count);
    assert(count == 1 && vars && vars[0] && strcmp(vars[0], "beta") == 0);
    for (int i = 0; i < count; i++) {
        KRT_FREE(vars[i]);
    }
    KRT_FREE(vars);
    test_fail_realloc_after = -1;
    test_fail_strdup_after = -1;
#endif

    KrtIrBuilderDestroy(builder);
    assert(KrtMemoryGetBlockCount() == baseline);
}

int main(void) {
    check_postorder();
    check_dominance_loops();
    check_phi_nested_df();
    check_phi_foreign_predecessor();
    check_large_block_ids();
    check_ssa_renaming_scope();
    check_ssa_renaming_loop();
    check_lower_phis_realloc_failure();
    check_merge_blocks();
    check_optimizer_copy_propagation();
    check_optimizer_cse();
    check_optimizer_strength_reduction();
    check_collect_vars();
    KrtMemorySafetyCleanup();
    puts("SSA and optimizer regression checks passed");
    return 0;
}
