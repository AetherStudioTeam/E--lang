#define KRT_IR_ASSERT_ENABLED 1
#include "Compiler/Middle/Ir/IrOptimizer.h"
#include "Compiler/Middle/Ir/IrSsa.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#ifdef KRT_TEST_ALLOC_WRAP
void* __real_KrtSafeCalloc(size_t count, size_t size, const char* file, int line);
char* __real_KrtIrArenaStrdup(KrtIRMemoryArena* arena, const char* str);
static int test_fail_calloc_after = -1;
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

static void check_global_number_initializer(void) {
    KrtIRGlobal global = {0};
    global.type = TOKEN_FLOAT64;
    global.has_initializer = 1;
    global.is_integer_initializer = true;
    global.init_integer = 42;
    KrtIrModuleSetGlobalNumberInitializer(&global, 1.5);
    assert(global.has_initializer == 1);
    assert(global.init_number == 1.5);
    assert(!global.is_integer_initializer);
    assert(global.init_integer == 0);
    KrtUInt128 bits = KrtIrGlobalInitialBits(&global);
    double value = 0;
    memcpy(&value, &bits, sizeof(value));
    assert(value == 1.5);
    KrtIrModuleSetGlobalNumberInitializer(NULL, 2.0);
}

static void check_function_validity(void) {
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    KrtIRFunction* forward = KrtIrFunctionCreate(builder, "ForwardDecl", NULL, -1, TOKEN_VOID);
    assert(forward && forward->param_count == -1);
    assert(KrtIrFunctionIsValid(forward));
    KRT_IR_ASSERT_VALID_FUNCTION(forward);
    KrtIRFunction* invalid = KrtIrFunctionCreate(builder, "InvalidDecl", NULL, -2, TOKEN_VOID);
    assert(invalid && invalid->param_count == -2);
    assert(!KrtIrFunctionIsValid(invalid));
    assert(!KrtIrFunctionIsValid(NULL));
    KrtIrBuilderDestroy(builder);
}

static void check_lazy_oom(void) {
    KrtLazyAllocManager manager;
    KrtIrLazyInit(&manager);
    void* target = NULL;
    assert(KrtIrLazyRecordAlloc(&manager, &target, SIZE_MAX));
    assert(KrtIrLazyPendingCount(&manager) == 1);
    assert(!KrtIrLazyFlush(&manager));
    assert(target == NULL);
    assert(KrtIrLazyPendingCount(&manager) == 1);
    assert(manager.processed_count == 0);
    assert(KrtIrLazyHasPending(&manager));
    KrtIrLazyDestroy(&manager);

    KrtIrLazyInit(&manager);
    void* huge = NULL;
    void* small = NULL;
    assert(KrtIrLazyRecordAlloc(&manager, &huge, SIZE_MAX));
    assert(KrtIrLazyRecordAlloc(&manager, &small, 16));
    assert(!KrtIrLazyFlushBatch(&manager, 2));
    assert(huge == NULL);
    assert(small != NULL);
    assert(KrtIrLazyPendingCount(&manager) == 1);
    assert(manager.processed_count == 1);
    KRT_FREE(small);
    KrtIrLazyDestroy(&manager);

    KrtIrLazyInit(&manager);
    char source_byte = 7;
    target = NULL;
    assert(KrtIrLazyRecordCopy(&manager, &target, &source_byte, SIZE_MAX));
    assert(!KrtIrLazyFlush(&manager));
    assert(target == NULL);
    assert(KrtIrLazyPendingCount(&manager) == 1);
    KrtIrLazyDestroy(&manager);

    KrtIrLazyInit(&manager);
    char buffer[4] = {1, 2, 3, 4};
    assert(KrtIrLazyRecordInit(&manager, buffer, sizeof(buffer)));
    assert(KrtIrLazyFlush(&manager));
    assert(buffer[0] == 0 && buffer[3] == 0);
    KrtIrLazyDestroy(&manager);

    assert(!KrtIrLazyRecordAlloc(NULL, &target, 16));
    assert(!KrtIrLazyRecordAlloc(&manager, NULL, 16));
    assert(!KrtIrLazyRecordCopy(&manager, NULL, NULL, 16));
    assert(!KrtIrLazyRecordInit(&manager, NULL, 16));
    assert(!KrtIrLazyFlush(NULL));
    assert(!KrtIrLazyFlushBatch(NULL, 1));
    assert(!KrtIrLazyFlushBatch(&manager, 0));

#ifdef KRT_TEST_ALLOC_WRAP
    KrtIrLazyInit(&manager);
    test_fail_calloc_after = 0;
    assert(!KrtIrLazyRecordAlloc(&manager, &target, 16));
    assert(KrtIrLazyPendingCount(&manager) == 0);
    test_fail_calloc_after = 0;
    assert(!KrtIrLazyRecordCopy(&manager, &target, NULL, 16));
    test_fail_calloc_after = 0;
    assert(!KrtIrLazyRecordInit(&manager, &target, 16));
    assert(KrtIrLazyPendingCount(&manager) == 0);
    KrtIrLazyDestroy(&manager);
#endif
}

static int profile_phase_calls = 0;

static KrtProfilePhase next_profile_phase(void) {
    profile_phase_calls++;
    return KRT_PROFILE_IR_OPT;
}

static void check_profile_scope(void) {
    KrtIrProfilerReset();
    profile_phase_calls = 0;
    int body_runs = 0;
    KRT_IR_PROFILE_SCOPE(next_profile_phase()) {
        body_runs++;
    }
    KRT_IR_PROFILE_SCOPE(next_profile_phase()) {
        body_runs++;
    }
    assert(body_runs == 2);
    assert(profile_phase_calls == 2);
#ifdef ENABLE_IR_PROFILING
    assert(g_ir_profiler.counts[KRT_PROFILE_IR_OPT] == 2);
    assert(g_ir_profiler.active[KRT_PROFILE_IR_OPT] == 0);
#else
    assert(g_ir_profiler.counts[KRT_PROFILE_IR_OPT] == 0);
#endif
    KrtIrProfilerReset();
}

static void check_profiler_total(void) {
    KrtIrProfilerReset();
    g_ir_profiler.times[KRT_PROFILE_LEXER] = 10.0;
    g_ir_profiler.counts[KRT_PROFILE_LEXER] = 1;
    g_ir_profiler.times[KRT_PROFILE_TOTAL] = 100.0;
    g_ir_profiler.counts[KRT_PROFILE_TOTAL] = 1;

    fflush(stdout);
    int saved_stdout = dup(fileno(stdout));
    assert(saved_stdout >= 0);
    FILE* capture = tmpfile();
    assert(capture);
    assert(dup2(fileno(capture), fileno(stdout)) >= 0);
    KrtIrProfilerPrint();
    fflush(stdout);
    assert(dup2(saved_stdout, fileno(stdout)) >= 0);
    close(saved_stdout);
    rewind(capture);
    char output[4096];
    size_t length = fread(output, 1, sizeof(output) - 1, capture);
    output[length] = '\0';
    fclose(capture);

    assert(strstr(output, "10.000") != NULL);
    assert(strstr(output, "110.000") == NULL);
    assert(strstr(output, "100.000") == NULL);
    KrtIrProfilerReset();
}

static void check_memory_tracking(void) {
    memset(&g_ir_memory_stats, 0, sizeof(g_ir_memory_stats));
    KrtIrMemoryTrackAlloc(100);
    assert(g_ir_memory_stats.current_used == 100);
    assert(g_ir_memory_stats.peak_used == 100);
    KrtIrMemoryTrackFree(150);
    assert(g_ir_memory_stats.current_used == 0);
    assert(g_ir_memory_stats.total_freed == 150);
    assert(g_ir_memory_stats.free_count == 1);

    memset(&g_ir_memory_stats, 0, sizeof(g_ir_memory_stats));
    KrtIrMemoryTrackAlloc(SIZE_MAX);
    assert(g_ir_memory_stats.total_allocated == SIZE_MAX);
    assert(g_ir_memory_stats.current_used == SIZE_MAX);
    assert(g_ir_memory_stats.peak_used == SIZE_MAX);
    KrtIrMemoryTrackAlloc(10);
    assert(g_ir_memory_stats.total_allocated == SIZE_MAX);
    assert(g_ir_memory_stats.current_used == SIZE_MAX);
    KrtIrMemoryTrackFree(SIZE_MAX);
    assert(g_ir_memory_stats.current_used == 0);
    KrtIrMemoryTrackFree(1);
    assert(g_ir_memory_stats.current_used == 0);
    memset(&g_ir_memory_stats, 0, sizeof(g_ir_memory_stats));
}

static void check_constant_propagation(void) {
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    KrtIRFunction* function = create_function(builder, "Propagate", 1);
    KrtIRValue last = {0};
    for (int i = 0; i < 300; i++) {
        last = KrtIrAdd(builder, KrtIrImm(builder, i), KrtIrImm(builder, 1));
        assert(last.type == KRT_IR_VALUE_TEMP);
    }
    assert(ir_optimize_constant_folding(builder->module, NULL));
    KrtIrAdd(builder, last, KrtIrImm(builder, 0));
    KrtIRInst* use = function->entry_block->last_inst;
    assert(use && use->opcode == KRT_IR_ADD && use->operand_count == 2);
    assert(use->operands[0].type == KRT_IR_VALUE_TEMP);
    assert(ir_optimize_constant_propagation(builder->module, NULL));
    assert(use->operands[0].type == KRT_IR_VALUE_INTEGER);
    assert(use->operands[0].data.integer == 300);
    KrtIrBuilderDestroy(builder);

    builder = KrtIrBuilderCreate();
    assert(builder);
    function = create_function(builder, "EmptyImm", 1);
    KrtIrNop(builder);
    KrtIRInst* empty_imm = function->entry_block->last_inst;
    assert(empty_imm && empty_imm->opcode == KRT_IR_NOP);
    empty_imm->opcode = KRT_IR_IMM;
    empty_imm->operand_count = 0;
    empty_imm->result.type = KRT_IR_VALUE_TEMP;
    empty_imm->result.data.index = 12345;
    assert(!ir_optimize_constant_propagation(builder->module, NULL));
    KrtIrBuilderDestroy(builder);
}

static void check_inlining_null_module(void) {
    IROptimizer optimizer = {0};
    assert(!ir_optimize_function_inlining(NULL, NULL));
    assert(!ir_optimize_function_inlining(NULL, &optimizer));
}

static void check_lower_phis_idempotent(void) {
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    KrtIRFunction* function = create_function(builder, "LowerPhisTwice", 1);
    KrtIRBasicBlock* pred = function->entry_block;
    KrtIRBasicBlock* phi_block = KrtIrBlockCreate(builder, "phi_block");
    assert(phi_block);
    KrtIrJump(builder, phi_block);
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

    KrtIrSsaLowerPhis(function, builder->arena);
    assert(pred->inst_count == 2);
    assert(pred->insts[0]->opcode == KRT_IR_COPY);
    assert(pred->insts[1]->opcode == KRT_IR_JUMP);
    assert(phi->inst == NULL);
    KrtIRBlockPhiList* phi_list = KrtIrBlockGetPhiList(phi_block);
    assert(phi_list && phi_list->head == NULL && phi_list->tail == NULL);

    KrtIrSsaLowerPhis(function, builder->arena);
    assert(pred->inst_count == 2);
    assert(pred->insts[0]->opcode == KRT_IR_COPY);
    assert(pred->insts[1]->opcode == KRT_IR_JUMP);
    KrtIrBuilderDestroy(builder);
}

static void check_var_new_version_strdup(void) {
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    KrtIRFunction* function = create_function(builder, "VarVersion", 1);
    KrtIRSSABuilder* ssa = KrtIrSsaBuilderCreate(builder);
    assert(ssa);
#ifdef KRT_TEST_ALLOC_WRAP
    test_fail_arena_strdup_after = 0;
    assert(KrtIrVarNewVersion(ssa, "x", NULL, function->entry_block, NULL) == NULL);
    assert(KrtIrVarGetVersion(ssa->var_table, "x") == NULL);
#endif
    KrtIRVarVersion* version = KrtIrVarNewVersion(ssa, "x", NULL, function->entry_block, NULL);
    assert(version && version->name && strcmp(version->name, "x") == 0 && version->version == 0);
    assert(KrtIrVarGetVersion(ssa->var_table, "x") == version);
    KrtIrSsaBuilderDestroy(ssa);
    KrtIrBuilderDestroy(builder);
}

int main(void) {
    check_global_number_initializer();
    check_function_validity();
    check_lazy_oom();
    check_profile_scope();
    check_profiler_total();
    check_memory_tracking();
    check_constant_propagation();
    check_inlining_null_module();
    check_lower_phis_idempotent();
    check_var_new_version_strdup();
    KrtMemorySafetyCleanup();
    puts("IR W3 regression checks passed");
    return 0;
}
