#include "Compiler/Middle/Ir/IrOptimizer.h"
#include "Compiler/Middle/Ir/IrSsa.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#ifdef KRT_TEST_ALLOC_WRAP
void* __real_KrtSafeCalloc(size_t count, size_t size, const char* file, int line);
void* __real_KrtIrArenaAlloc(KrtIRMemoryArena* arena, size_t size);
char* __real_KrtIrArenaStrdup(KrtIRMemoryArena* arena, const char* str);
static int test_fail_calloc_after = -1;
static int test_fail_arena_alloc_after = -1;
static int test_fail_arena_strdup_after = -1;

void* __wrap_KrtSafeCalloc(size_t count, size_t size, const char* file, int line) {
    if (test_fail_calloc_after == 0) {
        test_fail_calloc_after = -1;
        return NULL;
    }
    if (test_fail_calloc_after > 0) {
        test_fail_calloc_after--;
    }
    return __real_KrtSafeCalloc(count, size, file, line);
}

void* __wrap_KrtIrArenaAlloc(KrtIRMemoryArena* arena, size_t size) {
    if (test_fail_arena_alloc_after == 0) {
        test_fail_arena_alloc_after = -1;
        return NULL;
    }
    if (test_fail_arena_alloc_after > 0) {
        test_fail_arena_alloc_after--;
    }
    return __real_KrtIrArenaAlloc(arena, size);
}

char* __wrap_KrtIrArenaStrdup(KrtIRMemoryArena* arena, const char* str) {
    if (test_fail_arena_strdup_after == 0) {
        test_fail_arena_strdup_after = -1;
        return NULL;
    }
    if (test_fail_arena_strdup_after > 0) {
        test_fail_arena_strdup_after--;
    }
    return __real_KrtIrArenaStrdup(arena, str);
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

static KrtIRInst* make_store_inst(KrtIRBuilder* builder, const char* name) {
    KrtIrStore(builder, name, KrtIrImm(builder, 1));
    KrtIRInst* inst = builder->current_block->last_inst;
    assert(inst && inst->opcode == KRT_IR_COPY);
    inst->opcode = KRT_IR_STORE;
    inst->result.type = KRT_IR_VALUE_VOID;
    inst->result.data.name = NULL;
    inst->operands[0].type = KRT_IR_VALUE_VAR;
    inst->operands[0].value_type = TOKEN_INT32;
    inst->operands[0].data.name = KrtIrArenaStrdup(builder->arena, name);
    assert(inst->operands[0].data.name);
    inst->operand_count = 1;
    return inst;
}

static void check_var_table_validation(void) {
    size_t baseline = KrtMemoryGetBlockCount();
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    KrtIRFunction* func = create_function(builder, "VarTable", 1);
    KrtIRBasicBlock* block = func->entry_block;

    assert(KrtIrVarTableCreate(NULL, 8) == NULL);
    assert(KrtIrVarTableCreate(builder->arena, 0) == NULL);
    assert(KrtIrVarTableCreate(builder->arena, -4) == NULL);
    KrtIRVarTable* table = KrtIrVarTableCreate(builder->arena, 4);
    assert(table && table->bucket_count == 4 && table->var_count == 0);
    assert(KrtIrVarGetVersion(table, "x") == NULL);
    assert(KrtIrVarFindVersion(table, "x", block) == NULL);

    KrtIRSSABuilder* ssa = KrtIrSsaBuilderCreate(builder);
    assert(ssa && ssa->var_table);
    KrtIRVarVersion* v0 = KrtIrVarNewVersion(ssa, "x", NULL, block, NULL);
    KrtIRVarVersion* v1 = KrtIrVarNewVersion(ssa, "x", NULL, block, NULL);
    assert(v0 && v1 && v0->version == 0 && v1->version == 1);
    assert(KrtIrVarGetVersion(ssa->var_table, "x") == v1);
    KrtIrSsaBuilderDestroy(ssa);

    KrtIrBuilderDestroy(builder);
    assert(KrtMemoryGetBlockCount() == baseline);
}

static void check_long_versioned_name(void) {
    size_t baseline = KrtMemoryGetBlockCount();
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);

    char long_name[301];
    memset(long_name, 'a', 300);
    long_name[300] = '\0';
    char* versioned = KrtIrVarVersionedName(builder->arena, long_name, 12345);
    assert(versioned);
    assert(strlen(versioned) == 306);
    assert(strncmp(versioned, long_name, 300) == 0);
    assert(strcmp(versioned + 300, "_12345") == 0);
    assert(KrtIrVarVersionedName(builder->arena, NULL, 1) == NULL);
    assert(KrtIrVarVersionedName(NULL, "x", 1) == NULL);

    KrtIrBuilderDestroy(builder);
    assert(KrtMemoryGetBlockCount() == baseline);
}

static void check_phi_create_and_guards(void) {
    size_t baseline = KrtMemoryGetBlockCount();
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    KrtIRFunction* func = create_function(builder, "PhiGuards", 1);
    KrtIRBasicBlock* block = func->entry_block;
    KrtIrReturn(builder, KrtIrArg(builder, 0));

    assert(KrtIrPhiCreate(NULL, "v", NULL, 1, block) == NULL);
    assert(KrtIrPhiCreate(builder->arena, NULL, NULL, 1, block) == NULL);
    assert(KrtIrPhiCreate(builder->arena, "v", NULL, -1, block) == NULL);

    KrtIRPhi* phi0 = KrtIrPhiCreate(builder->arena, "v", NULL, 0, block);
    assert(phi0 && phi0->blocks == NULL && phi0->values == NULL);
    KrtIrPhiAddOperand(phi0, block, KrtIrArg(builder, 0), 0);

    KrtIRPhi* phi2 = KrtIrPhiCreate(builder->arena, "v", NULL, 2, block);
    assert(phi2 && phi2->blocks && phi2->values);
    assert(phi2->blocks[0] == NULL && phi2->values[0].type == KRT_IR_VALUE_VOID);
    KrtIrPhiAddOperand(phi2, block, KrtIrArg(builder, 0), 0);
    KrtIrPhiAddOperand(phi2, block, KrtIrImm(builder, 7), 1);
    assert(phi2->blocks[0] == block && phi2->values[0].type == KRT_IR_VALUE_ARG);
    assert(phi2->blocks[1] == block && phi2->values[1].type == KRT_IR_VALUE_IMM);
    KrtIrPhiAddOperand(phi2, block, KrtIrArg(builder, 0), 2);
    KrtIrPhiAddOperand(phi2, block, KrtIrArg(builder, 0), -1);

#ifdef KRT_TEST_ALLOC_WRAP
    test_fail_arena_strdup_after = 0;
    assert(KrtIrPhiCreate(builder->arena, "v", NULL, 1, block) == NULL);
    test_fail_arena_strdup_after = -1;
    test_fail_arena_alloc_after = 1;
    assert(KrtIrPhiCreate(builder->arena, "v", NULL, 1, block) == NULL);
    test_fail_arena_alloc_after = 2;
    assert(KrtIrPhiCreate(builder->arena, "v", NULL, 1, block) == NULL);
    test_fail_arena_alloc_after = -1;
#endif

    KrtIrBlockAddPhi(block, phi0);
#ifdef KRT_TEST_ALLOC_WRAP
    KrtIRPhi* phi3 = KrtIrPhiCreate(builder->arena, "w", NULL, 0, block);
    assert(phi3);
    KrtIRBasicBlock* empty_block = KrtIrBlockCreate(builder, "empty_phi");
    assert(empty_block);
    test_fail_calloc_after = 0;
    KrtIrBlockAddPhi(empty_block, phi3);
    test_fail_calloc_after = -1;
    assert(empty_block->phi_list == NULL);
    KrtIrBlockAddPhi(empty_block, phi3);
    assert(empty_block->phi_list && empty_block->phi_list->head == phi3 && empty_block->phi_list->tail == phi3);
#endif
    assert(block->phi_list && block->phi_list->head == phi0 && block->phi_list->tail == phi0);

    KrtIRInst* phi_inst = (KrtIRInst*)KrtIrArenaAlloc(builder->arena, sizeof(KrtIRInst));
    assert(phi_inst);
    memset(phi_inst, 0, sizeof(KrtIRInst));
    phi_inst->opcode = KRT_IR_NOP;
    phi_inst->result.type = KRT_IR_VALUE_VAR;
    phi_inst->result.data.name = KrtIrArenaStrdup(builder->arena, "v_0");
    assert(phi_inst->result.data.name);
    phi0->pred_count = 1;
    phi0->inst = phi_inst;
    KrtIrSsaLowerPhis(func, builder->arena);
    assert(block->last_inst && block->last_inst->opcode == KRT_IR_RETURN);

    KrtIrBuilderDestroy(builder);
    assert(KrtMemoryGetBlockCount() == baseline);
}

static void check_builder_create_failure(void) {
    size_t baseline = KrtMemoryGetBlockCount();
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);

#ifdef KRT_TEST_ALLOC_WRAP
    test_fail_calloc_after = 0;
    assert(KrtIrSsaBuilderCreate(builder) == NULL);
    test_fail_calloc_after = -1;
    test_fail_arena_alloc_after = 0;
    assert(KrtIrSsaBuilderCreate(builder) == NULL);
    test_fail_arena_alloc_after = -1;
    test_fail_arena_alloc_after = 1;
    assert(KrtIrSsaBuilderCreate(builder) == NULL);
    test_fail_arena_alloc_after = -1;
#endif

    KrtIRSSABuilder* ssa = KrtIrSsaBuilderCreate(builder);
    assert(ssa && ssa->var_table);
    KrtIrSsaBuilderDestroy(ssa);
    assert(KrtIrSsaBuilderCreate(NULL) == NULL);

    KrtIrBuilderDestroy(builder);
    assert(KrtMemoryGetBlockCount() == baseline);
}

static void check_replace_var_uses_suffix(void) {
    size_t baseline = KrtMemoryGetBlockCount();
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    KrtIRFunction* func = create_function(builder, "ReplaceUses", 1);
    KrtIRBasicBlock* block = func->entry_block;

    KrtIRValue one = KrtIrInteger(1, TOKEN_INT32);
    KrtIrAdd(builder, KrtIrLoad(builder, "foo_bar_0"), one);
    KrtIRInst* add_prefixed = block->insts[0];
    KrtIrAdd(builder, KrtIrLoad(builder, "foo_"), one);
    KrtIRInst* add_trailing = block->insts[1];
    KrtIrAdd(builder, KrtIrLoad(builder, "a__7"), one);
    KrtIRInst* add_double = block->insts[2];
    KrtIrAdd(builder, KrtIrLoad(builder, "plain"), one);
    KrtIRInst* add_plain = block->insts[3];
    KrtIrStore(builder, "baz_qux_12", one);
    KrtIRInst* store_result = block->insts[4];
    assert(block->inst_count == 5);

    KrtIrSsaReplaceVarUses(func, builder->arena);
    assert(strcmp(add_prefixed->operands[0].data.name, "foo_bar") == 0);
    assert(strcmp(add_trailing->operands[0].data.name, "foo_") == 0);
    assert(strcmp(add_double->operands[0].data.name, "a_") == 0);
    assert(strcmp(add_plain->operands[0].data.name, "plain") == 0);
    assert(strcmp(store_result->result.data.name, "baz_qux") == 0);

    KrtIrBuilderDestroy(builder);
    assert(KrtMemoryGetBlockCount() == baseline);
}

static void check_remove_store_syncs_list(void) {
    size_t baseline = KrtMemoryGetBlockCount();
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    KrtIRFunction* func = create_function(builder, "RemoveStore", 1);
    KrtIRBasicBlock* block = func->entry_block;

    KrtIRValue arg = KrtIrArg(builder, 0);
    KrtIRValue add = KrtIrAdd(builder, arg, KrtIrInteger(1, TOKEN_INT32));
    make_store_inst(builder, "x");
    KrtIrReturn(builder, add);
    assert(block->inst_count == 3);
    assert(!KrtIrSsaHasNoStore(func));

    KrtIrSsaRemoveStoreInsts(func);
    assert(block->inst_count == 2);
    assert(block->insts[0] && block->insts[0]->opcode == KRT_IR_ADD);
    assert(block->insts[1] && block->insts[1]->opcode == KRT_IR_RETURN);
    assert(block->insts[2] == NULL);
    assert(block->first_inst == block->insts[0]);
    assert(block->last_inst == block->insts[1]);
    assert(block->first_inst->next == block->last_inst);
    assert(block->last_inst->next == NULL);
    assert(KrtIrSsaHasNoStore(func));

    KrtIrBuilderDestroy(builder);
    assert(KrtMemoryGetBlockCount() == baseline);
}

static void check_dead_code_elimination(void) {
    size_t baseline = KrtMemoryGetBlockCount();
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    KrtIRFunction* func = create_function(builder, "DeadCode", 1);
    KrtIRBasicBlock* block = func->entry_block;

    KrtIRValue arg = KrtIrArg(builder, 0);
    KrtIRValue dead_add = KrtIrAdd(builder, arg, KrtIrInteger(1, TOKEN_INT32));
    KrtIRValue dead_div = KrtIrDiv(builder, arg, KrtIrInteger(2, TOKEN_INT32));
    KrtIRValue dead_mod = KrtIrMod(builder, arg, KrtIrInteger(3, TOKEN_INT32));
    KrtIRValue stack_alloc = KrtIrStackAlloc(builder, KrtIrInteger(4, TOKEN_INT32), 8);
    KrtIRValue used = KrtIrMul(builder, arg, KrtIrInteger(2, TOKEN_INT32));
    KrtIrReturn(builder, used);
    (void)dead_add;
    (void)dead_div;
    (void)dead_mod;
    (void)stack_alloc;

    KrtIrSsaOptimize(func);

    int has_add = 0;
    int has_div = 0;
    int has_mod = 0;
    int has_stackalloc = 0;
    int has_mul = 0;
    int has_return = 0;
    int linked = 0;
    for (KrtIRInst* inst = block->first_inst; inst; inst = inst->next) {
        assert(linked < block->inst_count);
        assert(block->insts[linked] == inst);
        linked++;
        if (inst->opcode == KRT_IR_ADD) {
            has_add = 1;
        } else if (inst->opcode == KRT_IR_DIV) {
            has_div = 1;
        } else if (inst->opcode == KRT_IR_MOD) {
            has_mod = 1;
        } else if (inst->opcode == KRT_IR_STACKALLOC) {
            has_stackalloc = 1;
        } else if (inst->opcode == KRT_IR_MUL) {
            has_mul = 1;
        } else if (inst->opcode == KRT_IR_RETURN) {
            has_return = 1;
        }
    }
    assert(linked == block->inst_count);
    assert(block->last_inst == block->insts[block->inst_count - 1]);
    assert(block->last_inst->next == NULL);
    assert(!has_add);
    assert(has_div && has_mod && has_stackalloc && has_mul && has_return);

    KrtIrBuilderDestroy(builder);
    assert(KrtMemoryGetBlockCount() == baseline);
}

static void check_rename_store_versions(void) {
    size_t baseline = KrtMemoryGetBlockCount();
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    KrtIRFunction* func = create_function(builder, "RenameStore", 1);
    KrtIRBasicBlock* block = func->entry_block;

    KrtIRInst* first_store = make_store_inst(builder, "x");
    KrtIrAdd(builder, KrtIrLoad(builder, "x"), KrtIrInteger(1, TOKEN_INT32));
    KrtIRInst* first_use = block->last_inst;
    KrtIRInst* second_store = make_store_inst(builder, "x");
    KrtIrAdd(builder, KrtIrLoad(builder, "x"), KrtIrInteger(2, TOKEN_INT32));
    KrtIRInst* second_use = block->last_inst;
    KrtIrReturn(builder, KrtIrArg(builder, 0));

    KrtIRSSABuilder* ssa = KrtIrSsaBuilderCreate(builder);
    assert(ssa);
    KrtIrSsaConstruct(ssa, func);
    assert(strcmp(first_store->operands[0].data.name, "x_0") == 0);
    assert(strcmp(second_store->operands[0].data.name, "x_1") == 0);
    assert(strcmp(first_use->operands[0].data.name, "x_0") == 0);
    assert(strcmp(second_use->operands[0].data.name, "x_1") == 0);
    assert(!KrtIrSsaHasNoStore(func));

    KrtIrSsaRemoveStoreInsts(func);
    assert(KrtIrSsaHasNoStore(func));
    KrtIrSsaBuilderDestroy(ssa);
    KrtIrBuilderDestroy(builder);
    assert(KrtMemoryGetBlockCount() == baseline);
}

static void check_optimizer_api(void) {
    size_t baseline = KrtMemoryGetBlockCount();
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    IROptimizer* optimizer = ir_optimizer_create();
    assert(optimizer);

    KrtIRFunction* func = create_function(builder, "OptimizeApi", 1);
    KrtIRValue folded = KrtIrAdd(builder, KrtIrImm(builder, 2), KrtIrImm(builder, 3));
    KrtIrReturn(builder, folded);
    (void)func;

    ir_optimize_module(optimizer, builder->module,
                       OPT_CONSTANT_FOLDING | OPT_DEAD_CODE_ELIMINATION | OPT_STRENGTH_REDUCTION | OPT_ALL);
    assert(ir_optimizer_get_total_optimizations(optimizer) >= 0);
    assert(ir_optimizer_get_time_spent(optimizer) >= 0.0);
    assert(ir_optimizer_get_constant_fold_count(optimizer) >= 0);
    assert(ir_optimizer_get_strength_reduce_count(optimizer) >= 0);
    assert(ir_optimizer_get_dead_code_count(optimizer) >= 0);
    assert(ir_optimizer_get_cse_count(optimizer) >= 0);
    assert(ir_optimizer_get_function_inline_count(optimizer) >= 0);
    assert(ir_optimizer_get_control_flow_count(optimizer) >= 0);

    ir_optimizer_destroy(optimizer);
    KrtIrBuilderDestroy(builder);
    assert(KrtMemoryGetBlockCount() == baseline);
}

int main(void) {
    check_var_table_validation();
    check_long_versioned_name();
    check_phi_create_and_guards();
    check_builder_create_failure();
    check_replace_var_uses_suffix();
    check_remove_store_syncs_list();
    check_dead_code_elimination();
    check_rename_store_versions();
    check_optimizer_api();
    KrtMemorySafetyCleanup();
    puts("SSA medium regression checks passed");
    return 0;
}
