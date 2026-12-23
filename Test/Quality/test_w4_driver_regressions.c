/* Regression checks for the W4 driver, pipeline and platform fixes. */
#include "Compiler/Driver/ConfigManager.h"
#include "Compiler/Driver/ParallelCompiler.h"
#include "Compiler/Driver/ProjectKrt.h"
#include "Compiler/Pipeline/CompilerPipeline.h"
#include "Compiler/Platform/PlatformAbstraction.h"
#include "Core/Utils/KrtCommon.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char g_workdir[1024];
static const char* g_fail_strdup_contains;
static int g_fail_strdup_skip;

char* test_strdup(const char* text, const char* file, int line) {
    if (g_fail_strdup_contains && text && strstr(text, g_fail_strdup_contains)) {
        if (g_fail_strdup_skip > 0) {
            g_fail_strdup_skip--;
        } else {
            return NULL;
        }
    }
    return KrtSafeStrdup(text, file, line);
}

static void write_text(const char* path, const char* text) {
    FILE* file = fopen(path, "wb");
    assert(file);
    size_t length = strlen(text);
    assert(fwrite(text, 1, length, file) == length);
    assert(fclose(file) == 0);
}

static void parse_main(KrtCompilePipeline* pipeline, const char* input_path) {
    pipeline->input_file = KRT_STRDUP(input_path);
    assert(pipeline->input_file);
    assert(KrtCompilePipelineReadSource(pipeline));
    assert(KrtCompilePipelinePreprocess(pipeline));
    assert(KrtCompilePipelineLex(pipeline));
    assert(KrtCompilePipelineParse(pipeline));
}

static void test_stdlib_missing_directory_reports_error(void) {
    char input_path[1024];
    char missing[1024];
    char empty[1024];
    snprintf(input_path, sizeof(input_path), "%s/stdlib_main.krt", g_workdir);
    snprintf(missing, sizeof(missing), "%s/no-such-stdlib-dir", g_workdir);
    snprintf(empty, sizeof(empty), "%s/empty-stdlib", g_workdir);
    write_text(input_path, "int32 main() { return 0; }\n");
    assert(mkdir(empty, 0700) == 0 || errno == EEXIST);
    KrtConfig config = {0};
    config.target_type = KRT_TARGET_IR;
    KrtCompilePipeline* pipeline = KrtCompilePipelineCreate(&config, NULL);
    assert(pipeline);
    parse_main(pipeline, input_path);
    assert(KrtCompilePipelineLoadStandardLibrary(pipeline, missing) == 0);
    assert(pipeline->success == 0);
    assert(strstr(pipeline->error_message, "Failed to scan standard library directory") != NULL);
    assert(KrtCompilePipelineLoadStandardLibrary(pipeline, NULL) == 0);
    assert(pipeline->success == 0);
    assert(strstr(pipeline->error_message, "Failed to scan standard library directory") != NULL);
    KrtCompilePipelineReset(pipeline);
    parse_main(pipeline, input_path);
    assert(KrtCompilePipelineLoadStandardLibrary(pipeline, empty) == 1);
    assert(pipeline->success == 1);
    KrtCompilePipelineDestroy(pipeline);
}

static void test_stdlib_scan_oom_cleans_up(void) {
    char directory[1024];
    char first[1024];
    char second[1024];
    char input_path[1024];
    snprintf(directory, sizeof(directory), "%s/oom-stdlib", g_workdir);
    assert(mkdir(directory, 0700) == 0 || errno == EEXIST);
    snprintf(first, sizeof(first), "%s/Alpha.krt", directory);
    snprintf(second, sizeof(second), "%s/Zeta.krt", directory);
    snprintf(input_path, sizeof(input_path), "%s/oom_main.krt", g_workdir);
    write_text(first, "int32 Alpha() { return 1; }\n");
    write_text(second, "int32 Zeta() { return 2; }\n");
    write_text(input_path, "int32 main() { return 0; }\n");
    KrtConfig config = {0};
    config.target_type = KRT_TARGET_IR;
    KrtCompilePipeline* pipeline = KrtCompilePipelineCreate(&config, NULL);
    assert(pipeline);
    parse_main(pipeline, input_path);
    g_fail_strdup_contains = "oom-stdlib";
    g_fail_strdup_skip = 1;
    int loaded = KrtCompilePipelineLoadStandardLibrary(pipeline, directory);
    g_fail_strdup_contains = NULL;
    g_fail_strdup_skip = 0;
    assert(loaded == 0);
    assert(pipeline->success == 0);
    assert(strstr(pipeline->error_message, "Failed to scan standard library directory") != NULL);
    KrtCompilePipelineDestroy(pipeline);
}

static void test_project_krt_set_var_oom(void) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/vars.krt", g_workdir);
    write_text(path, "function Configure(Project p) {\n"
                     "    var UniqueVarName = \"UniqueVarValue\";\n"
                     "    p.Name(UniqueVarName);\n"
                     "}\n");
    KrtProjectKrtConfig* loaded = KrtProjectKrtLoad(path);
    assert(loaded);
    assert(strcmp(loaded->project_name, "UniqueVarValue") == 0);
    KrtProjectKrtDestroy(loaded);

    g_fail_strdup_contains = "UniqueVarValue";
    assert(KrtProjectKrtLoad(path) == NULL);
    g_fail_strdup_contains = NULL;

    g_fail_strdup_contains = "UniqueVarName";
    assert(KrtProjectKrtLoad(path) == NULL);
    g_fail_strdup_contains = NULL;
}

static void test_platform_linux_create(void) {
#ifndef _WIN32
    KrtPlatform* platform = KrtPlatformCreate(KRT_CONFIG_PLATFORM_LINUX);
    assert(platform);
    assert(platform->is_directory);
    assert(platform->is_directory("."));
    assert(platform->is_absolute_path("/tmp"));
    assert(!platform->is_absolute_path("relative"));
    KrtPlatformDestroy(platform);
#endif
}

static void test_parallel_link_runtime_failure(void) {
    char input_path[1024];
    char output_path[1024];
    char final_path[1024];
    snprintf(input_path, sizeof(input_path), "%s/parallel_link.krt", g_workdir);
    snprintf(output_path, sizeof(output_path), "%s/parallel_link.kro", g_workdir);
    snprintf(final_path, sizeof(final_path), "%s/parallel_link.bin", g_workdir);
    write_text(input_path, "int32 main() { return 0; }\n");
    KrtConfig config = {0};
    config.target_type = KRT_TARGET_EXE;
    config.platform = KRT_CONFIG_PLATFORM_LINUX;
    ParallelCompiler* compiler = ParallelCompilerCreate(1, &config);
    assert(compiler);
    assert(ParallelCompilerAddFile(compiler, input_path, output_path, NULL, KRT_TARGET_KRO, 0) == 0);
    assert(ParallelCompilerExecute(compiler) == 0);
    assert(compiler->tasks[0]->result == 0);
    assert(compiler->tasks[0]->has_object_code);
    assert(ParallelCompilerLinkResults(compiler, final_path) == -1);
    ParallelCompilerDestroy(compiler);
}

int main(int argc, char** argv) {
    assert(argc >= 2);
    snprintf(g_workdir, sizeof(g_workdir), "%s", argv[1]);
    test_stdlib_missing_directory_reports_error();
    test_stdlib_scan_oom_cleans_up();
    test_project_krt_set_var_oom();
    test_platform_linux_create();
    test_parallel_link_runtime_failure();
    printf("W4 driver regressions passed\n");
    return 0;
}
