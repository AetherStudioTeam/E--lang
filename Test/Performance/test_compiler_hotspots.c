#include "Compiler/Driver/Preprocessor.h"
#include "Compiler/Frontend/Semantic/SymbolTable.h"
#include "Compiler/Pipeline/CompilerPipeline.h"
#include "Compiler/Driver/ParallelCompiler.h"
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>

#ifdef KRT_TEST_COARSE_STAT
/* Model two writes during one filesystem clock tick, regardless of host speed. */
int __real_stat(const char* path, struct stat* info);
int __wrap_stat(const char* path, struct stat* info) {
    int status = __real_stat(path, info);
    if (!status && strstr(path, "/Library.krt")) {
        info->st_mtim = (struct timespec){0};
        info->st_ctim = (struct timespec){0};
    }
    return status;
}
#endif

#define CHECK(value)                                                                                                   \
    do {                                                                                                               \
        if (!(value)) {                                                                                                \
            fprintf(stderr, "check failed at line %d: %s\n", __LINE__, #value);                                        \
            goto cleanup;                                                                                              \
        }                                                                                                              \
    } while (0)

static double now_seconds(void) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
        fprintf(stderr, "clock_gettime failed\n");
        exit(1);
    }
    return now.tv_sec + now.tv_nsec / 1e9;
}

static int write_source(const char* path, const char* source) {
    FILE* file = fopen(path, "wb");
    if (!file) {
        return 0;
    }
    size_t length = strlen(source);
    int ok = fwrite(source, 1, length, file) == length;
    return fclose(file) == 0 && ok;
}

static int preprocessor_test(int benchmark) {
    int status = 1;
    Preprocessor* pp = PreprocessorCreate();
    char* buffer = NULL;
    char* actual = NULL;
    CHECK(pp);
    CHECK(PreprocessorAddMacro(pp, "print", "Write"));
    CHECK(PreprocessorAddMacro(pp, "println", "WriteLine"));
    for (int i = 0; i < 256; i++) {
        char name[32];
        snprintf(name, sizeof(name), "M%d", i);
        CHECK(PreprocessorAddMacro(pp, name, "123"));
    }
    CHECK(PreprocessorAddMacro(pp, "M255", "999"));
    if (!benchmark) {
        const char* input = "print println footprint print_int M255 M25 M255x\n\"print M255\" 'M255' // print M255\n/* "
                            "println */ print";
        const char* expected = "Write WriteLine footprint print_int 999 123 M255x\n\"print M255\" 'M255' // print "
                               "M255\n/* println */ Write";
        actual = PreprocessorProcess(pp, input);
        CHECK(actual && strcmp(actual, expected) == 0);
        KRT_FREE(actual);
        actual = NULL;
        CHECK(PreprocessorAddMacro(pp, "M0", ""));
        actual = PreprocessorProcess(pp, "M0 M1");
        CHECK(actual && strcmp(actual, " 123") == 0);
        KRT_FREE(actual);
        actual = NULL;
    } else {
        const char* line = "ordinary_identifier + M63 + ordinary_identifier;\n";
        size_t width = strlen(line), count = 18000;
        buffer = malloc(width * count + 1);
        CHECK(buffer);
        for (size_t i = 0; i < count; i++) {
            memcpy(buffer + i * width, line, width);
        }
        buffer[width * count] = 0;
        double start = now_seconds();
        actual = PreprocessorProcess(pp, buffer);
        double duration = now_seconds() - start;
        CHECK(actual && strstr(actual, "+ 123 +"));
        printf("{\"preprocess_seconds\":%.9f,\"input_bytes\":%zu,\"macros\":%d}\n", duration, width * count,
               pp->macro_count);
        KRT_FREE(actual);
        actual = NULL;
        free(buffer);
        buffer = NULL;
    }
    status = 0;
cleanup:
    if (actual) {
        KRT_FREE(actual);
    }
    free(buffer);
    if (pp) {
        PreprocessorDestroy(pp);
    }
    return status;
}

static int symbols_test(int benchmark) {
    int status = 1;
    size_t baseline = KrtMemoryGetBlockCount();
    SymbolTable* table = symbol_table_create();
    CHECK(table);
    SymbolEntry* outer = symbol_table_define(table, "shadow", SYMBOL_VARIABLE, 1, NULL);
    CHECK(outer);
    for (int i = 0; i < 4000; i++) {
        char name[32];
        snprintf(name, sizeof(name), "symbol_%d", i);
        CHECK(symbol_table_define(table, name, SYMBOL_VARIABLE, i + 2, NULL));
    }
    symbol_table_push_scope(table);
    SymbolEntry* inner = symbol_table_define(table, "shadow", SYMBOL_VARIABLE, 3, NULL);
    CHECK(inner && inner != outer);
    CHECK(symbol_table_lookup_scope_chain(table, "shadow") == inner);
    CHECK(symbol_table_lookup_current_scope(table, "symbol_0") == NULL);
    CHECK(symbol_table_lookup_scope_chain(table, "symbol_0") != NULL);
    symbol_table_pop_scope(table);
    CHECK(table->symbol_count == 4001);
    CHECK(symbol_table_lookup_scope_chain(table, "shadow") == outer);
    if (benchmark) {
        double start = now_seconds();
        unsigned long long sum = 0;
        for (int i = 0; i < 160000; i++) {
            char name[32];
            snprintf(name, sizeof(name), "symbol_%d", i % 4000);
            SymbolEntry* entry = symbol_table_lookup_scope_chain(table, name);
            CHECK(entry);
            sum += entry->declaration_line;
        }
        printf("{\"symbol_seconds\":%.9f,\"lookups\":160000,\"checksum\":%llu}\n", now_seconds() - start, sum);
    }
    SymbolEntry* ns = symbol_table_define(table, "Nested", SYMBOL_NAMESPACE, 0, NULL);
    CHECK(ns);
    SymbolScope* saved = symbol_table_enter_nested_scope(table, ns);
    SymbolEntry* member = symbol_table_define(table, "member", SYMBOL_VARIABLE, 0, NULL);
    CHECK(saved && member);
    CHECK(symbol_table_lookup_scope_chain(ns->nested_table, "member") == member);
    CHECK(symbol_table_lookup(ns->nested_table, "member") == member);
    symbol_table_push_scope(table);
    CHECK(symbol_table_define(table, "member", SYMBOL_VARIABLE, 0, NULL) != member);
    CHECK(KrtSymbolTableLookupMember(ns->nested_table, "member") == member);
    symbol_table_pop_scope(table);
    symbol_table_exit_nested_scope(table, saved);
    CHECK(symbol_table_lookup_current_scope(table, "member") == NULL);
    CHECK(symbol_table_lookup(table, "member") == NULL);
    SymbolEntry* alias = symbol_table_define(table, "Alias", SYMBOL_NAMESPACE, 0, NULL);
    CHECK(alias);
    alias->nested_table = ns->nested_table;
    symbol_table_push_scope(table);
    SymbolEntry* first_alias = symbol_table_define(table, "A", SYMBOL_NAMESPACE, 0, NULL);
    SymbolEntry* second_alias = symbol_table_define(table, "B", SYMBOL_NAMESPACE, 0, NULL);
    CHECK(first_alias && second_alias);
    first_alias->nested_table = second_alias->nested_table = ns->nested_table;
    symbol_table_pop_scope(table);
    CHECK(KrtSymbolTableLookupMember(ns->nested_table, "member") == member);
    symbol_table_push_scope(table);
    SymbolEntry* local = symbol_table_define(table, "local", SYMBOL_VARIABLE, 0, NULL);
    CHECK(local);
    local->class_type_name = KRT_STRDUP("SomeType");
    CHECK(symbol_table_enter_nested_scope(table, ns));
    symbol_table_destroy(table);
    table = NULL;
    CHECK(KrtMemoryGetBlockCount() == baseline);

    table = symbol_table_create();
    CHECK(table);
    symbol_table_push_scope(table);
    CHECK(symbol_table_define(table, "incomplete", SYMBOL_VARIABLE, 0, NULL));
    symbol_table_destroy(table);
    table = NULL;
    CHECK(KrtMemoryGetBlockCount() == baseline);
    status = 0;
cleanup:
    if (table) {
        symbol_table_destroy(table);
    }
    return status;
}

static int parse_main(KrtCompilePipeline* pipeline, const char* input) {
    KrtCompilePipelineReset(pipeline);
    pipeline->input_file = KRT_STRDUP(input);
    return KrtCompilePipelineReadSource(pipeline) && KrtCompilePipelinePreprocess(pipeline) &&
           KrtCompilePipelineLex(pipeline) && KrtCompilePipelineParse(pipeline);
}

static int output_test(const char* directory) {
    int status = 1;
    char input[1024], folder[1024], output[1024];
    int targets[] = {KRT_TARGET_KRO, KRT_TARGET_ARM64};
    KrtCompilePipeline* pipeline = NULL;
    CHECK(!strcmp(KrtConfigGetLinkerConfig(KRT_CONFIG_PLATFORM_WINDOWS)->entry_point, "_start"));
    snprintf(input, sizeof(input), "%s/Main.krt", directory);
    CHECK(write_source(input, "int main() { return 42; }"));
    snprintf(folder, sizeof(folder), "%s/%0120d", directory, 1);
    CHECK(mkdir(folder, 0700) == 0);
    snprintf(folder, sizeof(folder), "%s/%0120d/%0120d", directory, 1, 2);
    CHECK(mkdir(folder, 0700) == 0);
    for (int i = 0; i < 2; i++) {
        KrtConfig config = {0};
        config.target_type = targets[i];
        pipeline = KrtCompilePipelineCreate(&config, NULL);
        CHECK(pipeline);
        snprintf(output, sizeof(output), "%s/%0120d/%0120d/object%d.kro", directory, 1, 2, i);
        CHECK(strlen(output) > 255);
        CHECK(KrtCompilePipelineExecute(pipeline, input, output));
        struct stat info;
        CHECK(stat(output, &info) == 0 && info.st_size > 0);
        KrtCompilePipelineReset(pipeline);
        CHECK(!KrtCompilePipelineExecute(pipeline, input, folder));
        CHECK(!KrtCompilePipelineGetSuccess(pipeline));
#ifdef __linux__
        if (access("/dev/full", W_OK) == 0) {
            KrtCompilePipelineReset(pipeline);
            CHECK(!KrtCompilePipelineExecute(pipeline, input, "/dev/full"));
            CHECK(!KrtCompilePipelineGetSuccess(pipeline));
        }
#endif
        KrtCompilePipelineDestroy(pipeline);
        pipeline = NULL;
    }
    status = 0;
cleanup:
    if (pipeline) {
        KrtCompilePipelineDestroy(pipeline);
    }
    return status;
}

typedef struct {
    const char* input;
    const char* directory;
    int result;
    int clear;
} CacheWorker;

static void* cache_worker(void* pointer) {
    CacheWorker* worker = pointer;
    KrtConfig config = {0};
    KrtCompilePipeline* pipeline = KrtCompilePipelineCreate(&config, NULL);
    worker->result = 1;
    for (int i = 0; i < 12; i++) {
        if (worker->clear) {
            KrtStdlibCacheClear();
        }
        if (!pipeline || !parse_main(pipeline, worker->input) ||
            !KrtCompilePipelineLoadStandardLibrary(pipeline, worker->directory) ||
            pipeline->ast->data.block.statement_count != 2 || KrtStdlibCacheLastError() ||
            strcmp(pipeline->ast->data.block.statements[1]->data.function_decl.name, "CachedValue")) {
            worker->result = 0;
            break;
        }
    }
    KrtCompilePipelineDestroy(pipeline);
    return NULL;
}

static int run_cache_workers(const char* input, const char* directory, int clear) {
    pthread_t threads[4];
    CacheWorker workers[4];
    int created = 0;
    int status = 0;
    for (int i = 0; i < 4; i++) {
        workers[i] = (CacheWorker){input, directory, 0, clear};
        if (pthread_create(&threads[i], NULL, cache_worker, &workers[i]) != 0) {
            fprintf(stderr, "check failed at line %d: pthread_create\n", __LINE__);
            status = 1;
            break;
        }
        created++;
    }
    for (int i = 0; i < created; i++) {
        if (pthread_join(threads[i], NULL) != 0) {
            fprintf(stderr, "check failed at line %d: pthread_join\n", __LINE__);
            status = 1;
        }
    }
    for (int i = 0; i < created; i++) {
        if (!workers[i].result) {
            fprintf(stderr, "check failed at line %d: workers[%d].result\n", __LINE__, i);
            status = 1;
        }
    }
    return status;
}

static int cache_test(const char* directory, int benchmark) {
    int status = 1;
    char library[1024], input[1024], output[1024];
    KrtConfig config = {0};
    KrtCompilePipeline* pipeline = NULL;
    KrtArena* raw_arena = NULL;
    FILE* file = NULL;
    snprintf(library, sizeof(library), "%s/Library.krt", directory);
    snprintf(input, sizeof(input), "%s/../Main.krt", directory);
    snprintf(output, sizeof(output), "%s/../Main.ir", directory);
    CHECK(write_source(input, "int32 main() { return 0; }"));
    CHECK(write_source(library, "int32 CachedValue(int32 input) { return 7; }"));
    config.target_type = KRT_TARGET_IR;
    pipeline = KrtCompilePipelineCreate(&config, NULL);
    CHECK(pipeline);
    KrtStdlibCacheClear();
    if (benchmark) {
        file = fopen(library, "wb");
        CHECK(file);
        for (int i = 0; i < 1200; i++) {
            fprintf(file, "int32 Cached%d(int32 v) { return (v + %d) * 3; }\n", i, i);
        }
        fclose(file);
        file = NULL;
        CHECK(parse_main(pipeline, input));
        double start = now_seconds();
        CHECK(KrtCompilePipelineLoadStandardLibrary(pipeline, directory));
        double cold = now_seconds() - start;
        double warm = 0;
        for (int i = 0; i < 8; i++) {
            CHECK(parse_main(pipeline, input));
            start = now_seconds();
            CHECK(KrtCompilePipelineLoadStandardLibrary(pipeline, directory));
            warm += now_seconds() - start;
        }
        printf("{\"stdlib_cold_seconds\":%.9f,\"stdlib_warm_seconds\":%.9f}\n", cold, warm / 8);
    } else {
        CHECK(parse_main(pipeline, input));
        CHECK(KrtCompilePipelineLoadStandardLibrary(pipeline, directory));
        CHECK(pipeline->ast->data.block.statement_count == 2);
        ASTNode* function = pipeline->ast->data.block.statements[1];
        CHECK(function->type == AST_FUNCTION_DECLARATION);
        CHECK(strcmp(function->data.function_decl.name, "CachedValue") == 0);
        CHECK(function->data.function_decl.parameter_count == 1);
        function->data.function_decl.name[0] = 'X';
        function->data.function_decl.parameters[0][0] = 'X';
        function->data.function_decl.parameter_types[0] = TOKEN_UINT64;
        function->data.function_decl.body->data.block.statements[0]->data.return_stmt.value->integer_value = 99;
        CHECK(parse_main(pipeline, input));
        CHECK(KrtCompilePipelineLoadStandardLibrary(pipeline, directory));
        function = pipeline->ast->data.block.statements[1];
        CHECK(strcmp(function->data.function_decl.name, "CachedValue") == 0);
        CHECK(strcmp(function->data.function_decl.parameters[0], "input") == 0);
        CHECK(function->data.function_decl.parameter_types[0] == TOKEN_INT32);
        CHECK(function->data.function_decl.body->data.block.statements[0]->data.return_stmt.value->integer_value == 7);
        pipeline->output_file = KRT_STRDUP(output);
        CHECK(KrtCompilePipelineSemantic(pipeline));
        CHECK(KrtCompilePipelineCodegen(pipeline));
        CHECK(write_source(library, "int32 CachedValue(int32 input) { return 8; }"));
        CHECK(parse_main(pipeline, input));
        CHECK(KrtCompilePipelineLoadStandardLibrary(pipeline, directory));
        function = pipeline->ast->data.block.statements[1];
        CHECK(function->data.function_decl.body->data.block.statements[0]->data.return_stmt.value->integer_value == 8);
        CHECK(run_cache_workers(input, directory, 0) == 0);
        unsigned long long hits, misses;
        KrtStdlibCacheGetStats(&hits, &misses);
        CHECK(hits >= 49 && misses == 2);
        raw_arena = KrtArenaCreateLocal(KRT_ARENA_DEFAULT_BLOCK_SIZE);
        CHECK(raw_arena);
        CHECK(KrtStdlibCacheClone(library, raw_arena, false));
        CHECK(KrtStdlibCacheClone(library, raw_arena, false));
        KrtStdlibCacheGetStats(&hits, &misses);
        CHECK(hits >= 50 && misses == 3);
        /* Raw imports and preprocessed libraries use separate cache entries. */
        CHECK(write_source(library, "int32 CachedValue(int32 input) { return 9; }"));
        ASTNode* updated = KrtStdlibCacheClone(library, raw_arena, false);
        CHECK(updated && updated->data.block.statement_count == 1);
        function = updated->data.block.statements[0];
        CHECK(function->data.function_decl.body->data.block.statements[0]->data.return_stmt.value->integer_value == 9);
        CHECK(write_source(library, "int32 CachedValue(int32 input) { println(1); return 9; }"));
        CHECK(KrtStdlibCacheClone(library, raw_arena, true));
        KrtStdlibCacheGetStats(&hits, &misses);
        unsigned long long previous_hits = hits;
        CHECK(KrtStdlibCacheClone(library, raw_arena, true));
        KrtStdlibCacheGetStats(&hits, &misses);
        CHECK(hits == previous_hits + 1);
        CHECK(!KrtStdlibCacheClone(NULL, raw_arena, false));
        CHECK(KrtStdlibCacheLastError());
        CHECK(run_cache_workers(input, directory, 1) == 0);
        CHECK(KrtStdlibCacheLastError());
        CHECK(KrtStdlibCacheClone(library, raw_arena, false));
        CHECK(!KrtStdlibCacheLastError());
        CHECK(write_source(library, "int32 Factory() { var f = function (Box b) => 1; return 0; }"));
        ASTNode* original = KrtStdlibCacheClone(library, raw_arena, false);
        CHECK(original);
        ASTNode* body = original->data.block.statements[0]->data.function_decl.body;
        ASTNode* lambda = body->data.block.statements[0]->data.variable_decl.value;
        CHECK(lambda && lambda->type == AST_LAMBDA_EXPRESSION);
        lambda->data.lambda_expr.parameter_types[0].type_name[0] = 'X';
        ASTNode* fresh = KrtStdlibCacheClone(library, raw_arena, false);
        CHECK(fresh);
        body = fresh->data.block.statements[0]->data.function_decl.body;
        lambda = body->data.block.statements[0]->data.variable_decl.value;
        KrtStdlibCacheClear();
        CHECK(!strcmp(lambda->data.lambda_expr.parameter_types[0].type_name, "Box"));
        KrtArenaDestroy(raw_arena);
        raw_arena = NULL;
        CHECK(write_source(library, "int*? CachedPointer(fn(int*) -> int*? callback, int* p) { "
                                    "unsafe(using krt.mem;) { let q: int*? = callback(p); "
                                    "if (q is int* hit) { *hit = 7; } } return p; }"));
        raw_arena = KrtArenaCreateLocal(KRT_ARENA_DEFAULT_BLOCK_SIZE);
        CHECK(raw_arena);
        ASTNode* pointer_ast = KrtStdlibCacheClone(library, raw_arena, false);
        CHECK(pointer_ast);
        ASTNode* pointer_fn = pointer_ast->data.block.statements[0];
        CHECK(pointer_fn->function_type->result.pointer_depth == 1);
        CHECK(pointer_fn->function_type->parameters[0].function->result.nullable);
        pointer_fn->function_type->parameters[0].function->result.pointer_depth = 9;
        ASTNode* unsafe_node = pointer_fn->data.function_decl.body->data.block.statements[0];
        unsafe_node->data.unsafe_call.permissions[0][0] = 'X';
        ASTNode* pattern = unsafe_node->data.unsafe_call.expression->data.block.statements[1]->data.if_stmt.condition;
        pattern->data.is_expr.binding_name[0] = 'X';
        KrtArenaDestroy(raw_arena);
        raw_arena = NULL;
        raw_arena = KrtArenaCreateLocal(KRT_ARENA_DEFAULT_BLOCK_SIZE);
        CHECK(raw_arena);
        pointer_ast = KrtStdlibCacheClone(library, raw_arena, false);
        CHECK(pointer_ast);
        pointer_fn = pointer_ast->data.block.statements[0];
        CHECK(pointer_fn->function_type->parameters[0].function->result.pointer_depth == 1);
        unsafe_node = pointer_fn->data.function_decl.body->data.block.statements[0];
        CHECK(strcmp(unsafe_node->data.unsafe_call.permissions[0], "krt.mem") == 0);
        pattern = unsafe_node->data.unsafe_call.expression->data.block.statements[1]->data.if_stmt.condition;
        CHECK(strcmp(pattern->data.is_expr.binding_name, "hit") == 0);
        KrtArenaDestroy(raw_arena);
        raw_arena = NULL;
        CHECK(
            write_source(library, "int32 Broken() { uint128 n = 340282366920938463463374607431768211456; return 0; }"));
        CHECK(parse_main(pipeline, input));
        CHECK(!KrtCompilePipelineLoadStandardLibrary(pipeline, directory));
        CHECK(unlink(library) == 0);
        CHECK(parse_main(pipeline, input));
        CHECK(KrtCompilePipelineLoadStandardLibrary(pipeline, directory));
        CHECK(pipeline->ast->data.block.statement_count == 1);
    }
    status = 0;
cleanup:
    if (file) {
        fclose(file);
    }
    if (raw_arena) {
        KrtArenaDestroy(raw_arena);
    }
    if (pipeline) {
        KrtCompilePipelineDestroy(pipeline);
    }
    KrtStdlibCacheClear();
    return status;
}

static int parallel_test(const char* directory, int large, int workers) {
    int status = 1;
    KrtConfig config = {0};
    config.target_type = KRT_TARGET_IR;
    config.platform = KRT_CONFIG_PLATFORM_LINUX;
    ParallelCompiler* compiler = ParallelCompilerCreate(workers, &config);
    FILE* file = NULL;
    CHECK(compiler && !compiler->thread_pool);
    for (int i = 0; i < 8; i++) {
        char input[1024], output[1024];
        snprintf(input, sizeof(input), "%s/input%d.krt", directory, i);
        snprintf(output, sizeof(output), "%s/output%d.ir", directory, i);
        file = fopen(input, "wb");
        CHECK(file);
        fprintf(file, "int32 main() { return %d; }\n", i + 40);
        if (large) {
            for (int j = 0; j < 2200; j++) {
                fputs("// padding makes this job large enough to schedule in parallel\n", file);
            }
        }
        fclose(file);
        file = NULL;
        CHECK(ParallelCompilerAddFile(compiler, input, output, NULL, KRT_TARGET_IR, 0) == 0);
    }
    CHECK(ParallelCompilerExecute(compiler) == 0);
    CHECK(compiler->stats.succeeded == 8 && compiler->stats.failed == 0);
    CHECK((compiler->thread_pool != NULL) == (workers > 1));
    for (int i = 0; i < 8; i++) {
        char path[1024], expected[64], data[4096];
        snprintf(path, sizeof(path), "%s/output%d.ir", directory, i);
        snprintf(expected, sizeof(expected), "return %d\n", i + 40);
        file = fopen(path, "rb");
        CHECK(file);
        size_t length = fread(data, 1, sizeof(data) - 1, file);
        data[length] = 0;
        fclose(file);
        file = NULL;
        CHECK(strstr(data, expected));
    }
    ParallelCompilerDestroy(compiler);
    compiler = NULL;
    status = 0;
cleanup:
    if (file) {
        fclose(file);
    }
    if (compiler) {
        ParallelCompilerDestroy(compiler);
    }
    return status;
}

static int parallel_benchmark(const char* directory) {
    int status = 1;
    char inputs[64][1024], outputs[64][1024];
    KrtConfig config = {0};
    ParallelCompiler* compiler = NULL;
    double start;
    for (int i = 0; i < 64; i++) {
        snprintf(inputs[i], sizeof(inputs[i]), "%s/input%d.krt", directory, i);
        snprintf(outputs[i], sizeof(outputs[i]), "%s/output%d.ir", directory, i);
        CHECK(write_source(inputs[i], "int32 main() { return 42; }\n"));
    }
    config.target_type = KRT_TARGET_IR;
    config.platform = KRT_CONFIG_PLATFORM_LINUX;
    start = now_seconds();
    compiler = ParallelCompilerCreate(4, &config);
    CHECK(compiler);
    for (int i = 0; i < 64; i++) {
        CHECK(ParallelCompilerAddFile(compiler, inputs[i], outputs[i], NULL, KRT_TARGET_IR, 0) == 0);
    }
    CHECK(ParallelCompilerExecute(compiler) == 0);
    CHECK(compiler->stats.succeeded == 64);
    ParallelCompilerDestroy(compiler);
    compiler = NULL;
    printf("{\"batch_seconds\":%.9f,\"files\":64}\n", now_seconds() - start);
    status = 0;
cleanup:
    if (compiler) {
        ParallelCompilerDestroy(compiler);
    }
    return status;
}

int main(int argc, char** argv) {
    int status = 1;
    KrtMemorySafetyInit();
    if (argc < 2) {
        return 2;
    }
    if (strcmp(argv[1], "preprocessor") == 0) {
        return preprocessor_test(0);
    }
    if (strcmp(argv[1], "symbols") == 0) {
        return symbols_test(0);
    }
    if (strcmp(argv[1], "bench_preprocessor") == 0) {
        return preprocessor_test(1);
    }
    if (strcmp(argv[1], "bench_symbols") == 0) {
        return symbols_test(1);
    }
    if (argc < 3) {
        return 2;
    }
    if (strcmp(argv[1], "cache") == 0) {
        return cache_test(argv[2], 0);
    }
    if (strcmp(argv[1], "output") == 0) {
        return output_test(argv[2]);
    }
    if (strcmp(argv[1], "bench_cache") == 0) {
        return cache_test(argv[2], 1);
    }
    if (strcmp(argv[1], "bench_parallel") == 0) {
        return parallel_benchmark(argv[2]);
    }
    if (strcmp(argv[1], "parallel_small") == 0) {
        CHECK(parallel_test(argv[2], 0, 1) == 0);
        status = parallel_test(argv[2], 0, 4);
        goto cleanup;
    }
    if (strcmp(argv[1], "parallel_large") == 0) {
        return parallel_test(argv[2], 1, 4);
    }
    return 2;
cleanup:
    return status;
}
