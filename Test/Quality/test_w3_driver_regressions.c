/* Regression checks for the W3 driver, pipeline, build and platform fixes. */
#include "Compiler/Build/BuildSystem.h"
#include "Compiler/Driver/ArkLinkIntegration.h"
#include "Compiler/Driver/ConfigManager.h"
#include "Compiler/Driver/ParallelCompiler.h"
#include "Compiler/Driver/Project.h"
#include "Compiler/Driver/ProjectKrt.h"
#include "Compiler/Driver/TaskManager.h"
#include "Compiler/Middle/Ir/IrOptimizer.h"
#include "Compiler/Pipeline/CompilerPipeline.h"
#include "Compiler/Platform/PlatformAbstraction.h"
#include "Core/Utils/KrtCommon.h"
#include "Core/Utils/Path.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

static char g_workdir[1024];

static int g_fail_optimizer_alloc;
static int g_fail_malloc_size;
static int g_fail_malloc_skip;
static int g_fail_realloc_size;
static const char* g_fail_strdup_text;
static int g_fail_strdup_skip;

void* test_calloc(size_t count, size_t size, const char* file, int line) {
    if (g_fail_optimizer_alloc && count == 1 && size == sizeof(IROptimizer)) {
        return NULL;
    }
    return KrtSafeCalloc(count, size, file, line);
}

void* test_malloc(size_t size, const char* file, int line) {
    if (g_fail_malloc_size > 0 && size == (size_t)g_fail_malloc_size) {
        if (g_fail_malloc_skip > 0) {
            g_fail_malloc_skip--;
        } else {
            return NULL;
        }
    }
    return KrtSafeMalloc(size, file, line);
}

void* test_realloc(void* pointer, size_t size, const char* file, int line) {
    if (g_fail_realloc_size > 0 && size == (size_t)g_fail_realloc_size) {
        return NULL;
    }
    return KrtSafeRealloc(pointer, size, file, line);
}

char* test_strdup(const char* text, const char* file, int line) {
    if (g_fail_strdup_text && text && strcmp(text, g_fail_strdup_text) == 0) {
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

static int read_text(const char* path, char* out, size_t out_size) {
    FILE* file = fopen(path, "rb");
    if (!file) {
        return 0;
    }
    size_t count = fread(out, 1, out_size - 1, file);
    out[count] = '\0';
    fclose(file);
    return 1;
}

static int g_capture_saved_fd = -1;
static char g_capture_path[1024];

static void capture_begin(FILE* stream, const char* path) {
    fflush(stream);
    g_capture_saved_fd = dup(fileno(stream));
    assert(g_capture_saved_fd >= 0);
    int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0600);
    assert(fd >= 0);
    assert(dup2(fd, fileno(stream)) >= 0);
    close(fd);
    snprintf(g_capture_path, sizeof(g_capture_path), "%s", path);
}

static void capture_end(FILE* stream, char* out, size_t out_size) {
    fflush(stream);
    assert(dup2(g_capture_saved_fd, fileno(stream)) >= 0);
    close(g_capture_saved_fd);
    g_capture_saved_fd = -1;
    assert(read_text(g_capture_path, out, out_size));
}

static void test_runtime_object_names(void) {
    int count = -1;
    const char* const* names = KrtArkLinkRuntimeObjectNames(&count);
    assert(names);
    assert(count == 6);
    const char* expected[] = {"runtime.o", "krt_memory.o", "krt_string.o", "krt_printf.o", "krt_misc.o", "allocator.o"};
    for (int i = 0; i < count; i++) {
        assert(strcmp(names[i], expected[i]) == 0);
    }
    assert(names[count] == NULL);
    assert(KrtArkLinkRuntimeObjectNames(NULL) == names);
}

static void test_build_execute_clears_error(const char* valid_kro) {
    KrtConfig* config = KrtConfigCreate();
    assert(config);
    KrtBuildContext* ctx = KrtBuildContextCreate(config, NULL);
    assert(ctx);
    assert(KrtBuildExecute(ctx, "", "out") == 0);
    assert(strcmp(KrtBuildGetError(ctx), "Invalid build arguments") == 0);
    assert(KrtBuildExecute(ctx, "input.txt", "out") == 0);
    assert(strstr(KrtBuildGetError(ctx), "Unsupported input format") != NULL);
    if (valid_kro) {
        char output[1024];
        snprintf(output, sizeof(output), "%s.linked", valid_kro);
        assert(KrtBuildExecute(ctx, valid_kro, output) == 1);
        assert(strcmp(KrtBuildGetError(ctx), "Build failed") == 0);
        unlink(output);
    }
    KrtBuildContextDestroy(ctx);
    KrtConfigDestroy(config);
}

static void test_config_validate(void) {
    KrtConfig* config = KrtConfigCreate();
    assert(config);
    config->input_file = NULL;
    assert(KrtConfigValidate(config) == 0);
    config->input_file = "";
    assert(KrtConfigValidate(config) == 0);
    config->input_file = "main.krt";
    assert(KrtConfigValidate(config) == 1);
    config->create_project = 1;
    config->input_file = "";
    assert(KrtConfigValidate(config) == 1);
    KrtConfigDestroy(config);
}

static void test_parallel_compiler_overflow(void) {
    ParallelCompiler* compiler = ParallelCompilerCreate(1, NULL);
    assert(compiler);
    compiler->task_count = INT_MAX;
    assert(ParallelCompilerAddFile(compiler, "in.krt", "out.asm", "out.o", 0, 0) == -1);
    compiler->task_count = -1;
    assert(ParallelCompilerAddFile(compiler, "in.krt", "out.asm", "out.o", 0, 0) == -1);
    compiler->task_count = 0;
    assert(ParallelCompilerAddFile(compiler, "in.krt", "out.asm", "out.o", 0, 0) == 0);
    assert(compiler->task_count == 1);
    ParallelCompilerDestroy(compiler);
}

static void test_parallel_compiler_default_platform(void) {
    char bin_dir[1024];
    char nasm_path[1024];
    char log_path[1024];
    char input_path[1024];
    char asm_path[1024];
    char obj_path[1024];
    snprintf(bin_dir, sizeof(bin_dir), "%s/fakebin", g_workdir);
    assert(mkdir(bin_dir, 0700) == 0 || errno == EEXIST);
    snprintf(nasm_path, sizeof(nasm_path), "%s/nasm", bin_dir);
    snprintf(log_path, sizeof(log_path), "%s/nasm.log", g_workdir);
    write_text(nasm_path, "#!/bin/sh\n"
                          "echo \"$@\" > \"$NASM_LOG\"\n"
                          "out=\"\"\n"
                          "while [ $# -gt 0 ]; do\n"
                          "  if [ \"$1\" = \"-o\" ]; then out=\"$2\"; shift 2; else shift; fi\n"
                          "done\n"
                          ": > \"$out\"\n"
                          "exit 0\n");
    assert(chmod(nasm_path, 0700) == 0);
    snprintf(input_path, sizeof(input_path), "%s/parallel.krt", g_workdir);
    snprintf(asm_path, sizeof(asm_path), "%s/parallel.asm", g_workdir);
    snprintf(obj_path, sizeof(obj_path), "%s/parallel.o", g_workdir);
    write_text(input_path, "int32 main() { return 0; }\n");

    const char* old_path = getenv("PATH");
    char saved_path[4096];
    snprintf(saved_path, sizeof(saved_path), "%s", old_path ? old_path : "");
    char new_path[4096];
    snprintf(new_path, sizeof(new_path), "%s:%s", bin_dir, saved_path);
    assert(setenv("PATH", new_path, 1) == 0);
    assert(setenv("NASM_LOG", log_path, 1) == 0);

    ParallelCompiler* compiler = ParallelCompilerCreate(1, NULL);
    assert(compiler);
    assert(ParallelCompilerAddFile(compiler, input_path, asm_path, obj_path, KRT_TARGET_ASM, 0) == 0);
    assert(ParallelCompilerExecute(compiler) == 0);
    assert(compiler->tasks[0]->result == 0);
    ParallelCompilerDestroy(compiler);

    assert(setenv("PATH", saved_path, 1) == 0);
    char log[1024];
    assert(read_text(log_path, log, sizeof(log)));
    assert(strstr(log, "-f elf64") != NULL);
    assert(strstr(log, "win64") == NULL);
}

static void test_platform_path_join(void) {
    char buffer[64];
    KrtPlatformPathJoin(NULL, buffer, sizeof(buffer), "base", "part");
    assert(strcmp(buffer, "base/part") == 0);
    KrtPlatformPathJoin(NULL, buffer, sizeof(buffer), "", "part");
    assert(strcmp(buffer, "part") == 0);
    KrtPlatformPathJoin(NULL, buffer, sizeof(buffer), "base", "");
    assert(strcmp(buffer, "base") == 0);
    KrtPlatformPathJoin(NULL, buffer, sizeof(buffer), "base/", "part");
    assert(strcmp(buffer, "base/part") == 0);
    KrtPlatformPathJoin(NULL, buffer, sizeof(buffer), "base", "/abs");
    assert(strcmp(buffer, "/abs") == 0);
    KrtPlatform* platform = KrtPlatformCreate(KRT_CONFIG_PLATFORM_LINUX);
    assert(platform);
    KrtPlatformPathJoin(platform, buffer, sizeof(buffer), "base", "part");
    assert(strcmp(buffer, "base/part") == 0);
    KrtPlatformDestroy(platform);
}

static void test_task_manager_summary(void) {
    char output[2048];
    char capture[1024];
    snprintf(capture, sizeof(capture), "%s/summary.txt", g_workdir);
    KrtBuildSummaryReset();
    KrtTaskStats* stats = KrtGetGlobalTaskStats();
    KrtTaskReport("compile", "x.krt", KRT_TASK_RESULT_FAILED, 0.0, stats);
    assert(stats->failed == 1);
    capture_begin(stdout, capture);
    KrtPrintBuildSummary();
    capture_end(stdout, output, sizeof(output));
    assert(strstr(output, "BUILD FAILED") != NULL);

    KrtBuildSummaryReset();
    stats = KrtGetGlobalTaskStats();
    KrtTaskReport("compile", "x.krt", KRT_TASK_RESULT_EXECUTED, 0.0, stats);
    capture_begin(stdout, capture);
    KrtPrintBuildSummary();
    capture_end(stdout, output, sizeof(output));
    assert(strstr(output, "BUILD SUCCESSFUL") != NULL);
    KrtBuildSummaryReset();
}

static void test_project_krt_save_negative_enum(void) {
    KrtProjectKrtConfig config = {0};
    config.project_name = "Negative";
    config.output_name = "out";
    config.type = (KrtProjectType)-1;
    config.compile_together = true;
    char path[1024];
    snprintf(path, sizeof(path), "%s/negative.krt", g_workdir);
    assert(KrtProjectKrtSave(&config, path) == 0);
    char content[2048];
    assert(read_text(path, content, sizeof(content)));
    assert(strstr(content, "p.Type(\"console\")") != NULL);
    const char* names[] = {"console", "library", "web", "system"};
    for (int type = 0; type <= 3; type++) {
        config.type = (KrtProjectType)type;
        assert(KrtProjectKrtSave(&config, path) == 0);
        assert(read_text(path, content, sizeof(content)));
        char expected[64];
        snprintf(expected, sizeof(expected), "p.Type(\"%s\")", names[type]);
        assert(strstr(content, expected) != NULL);
    }
}

static void test_project_krt_save_write_failure(void) {
    KrtProjectKrtConfig config = {0};
    config.project_name = "WriteFail";
    config.output_name = "out";
    config.type = KRT_PROJ_TYPE_CONSOLE;
    config.compile_together = true;
    char path[1024];
    snprintf(path, sizeof(path), "%s/writefail.krt", g_workdir);
    struct rlimit old_limit;
    assert(getrlimit(RLIMIT_FSIZE, &old_limit) == 0);
    struct sigaction old_action;
    struct sigaction ignore_action;
    memset(&ignore_action, 0, sizeof(ignore_action));
    ignore_action.sa_handler = SIG_IGN;
    assert(sigaction(SIGXFSZ, &ignore_action, &old_action) == 0);
    struct rlimit small_limit = old_limit;
    small_limit.rlim_cur = 32;
    assert(setrlimit(RLIMIT_FSIZE, &small_limit) == 0);
    int result = KrtProjectKrtSave(&config, path);
    assert(setrlimit(RLIMIT_FSIZE, &old_limit) == 0);
    assert(sigaction(SIGXFSZ, &old_action, NULL) == 0);
    assert(result == -1);
    unlink(path);
}

static void test_project_krt_save_roundtrip(void) {
    KrtProjectKrtConfig config = {0};
    config.project_name = "RoundTrip";
    config.output_name = "Program";
    config.type = KRT_PROJ_TYPE_LIBRARY;
    config.compile_together = false;
    char* sources[] = {"Main.krt", "Other.krt"};
    char* libraries[] = {"Math.kro"};
    config.sources = sources;
    config.source_count = 2;
    config.libraries = libraries;
    config.library_count = 1;
    char path[1024];
    snprintf(path, sizeof(path), "%s/roundtrip.krt", g_workdir);
    assert(KrtProjectKrtSave(&config, path) == 0);
    KrtProjectKrtConfig* loaded = KrtProjectKrtLoad(path);
    assert(loaded);
    assert(strcmp(loaded->project_name, "RoundTrip") == 0);
    assert(strcmp(loaded->output_name, "Program") == 0);
    assert(loaded->type == KRT_PROJ_TYPE_LIBRARY);
    assert(loaded->compile_together == false);
    assert(loaded->source_count == 2);
    assert(strcmp(loaded->sources[0], "Main.krt") == 0);
    assert(strcmp(loaded->sources[1], "Other.krt") == 0);
    assert(loaded->library_count == 1);
    assert(strcmp(loaded->libraries[0], "Math.kro") == 0);
    KrtProjectKrtDestroy(loaded);
}

static void test_project_krt_path_truncation(void) {
    char long_dir[2048];
    memset(long_dir, 'a', sizeof(long_dir) - 1);
    long_dir[sizeof(long_dir) - 1] = '\0';
    assert(KrtProjectKrtResolveProjectFile(long_dir) == NULL);
    assert(KrtProjectKrtFindLibrary(long_dir, "Math") == NULL);
    char long_name[2048];
    memset(long_name, 'b', sizeof(long_name) - 1);
    long_name[sizeof(long_name) - 1] = '\0';
    assert(KrtProjectKrtFindLibrary(NULL, long_name) == NULL);
}

static void test_project_krt_short_circuit(void) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/short.krt", g_workdir);
    write_text(path, "function Configure(Project p) {\n"
                     "    p.Name(\"Short\");\n"
                     "    p.Type(\"console\");\n"
                     "    p.Output(\"Program\");\n"
                     "    if (false && unknownFlag) {\n"
                     "        p.Name(\"Never\");\n"
                     "    }\n"
                     "    if (true || unknownFlag) {\n"
                     "        p.Name(\"Always\");\n"
                     "    }\n"
                     "}\n");
    KrtProjectKrtConfig* loaded = KrtProjectKrtLoad(path);
    assert(loaded);
    assert(strcmp(loaded->project_name, "Always") == 0);
    KrtProjectKrtDestroy(loaded);

    write_text(path, "function Configure(Project p) {\n"
                     "    p.Name(\"Short\");\n"
                     "    if (true && unknownFlag) {\n"
                     "        p.Name(\"Never\");\n"
                     "    }\n"
                     "}\n");
    assert(KrtProjectKrtLoad(path) == NULL);
}

static void test_project_krt_defaults_and_oom(void) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/defaults.krt", g_workdir);
    write_text(path, "function Configure(Project p) {\n"
                     "    p.Type(\"console\");\n"
                     "}\n");
    KrtProjectKrtConfig* loaded = KrtProjectKrtLoad(path);
    assert(loaded);
    assert(strcmp(loaded->project_name, "Untitled") == 0);
    assert(strcmp(loaded->output_name, "Untitled") == 0);
    KrtProjectKrtDestroy(loaded);

    g_fail_strdup_text = "Untitled";
    g_fail_strdup_skip = 0;
    assert(KrtProjectKrtLoad(path) == NULL);
    g_fail_strdup_text = NULL;

    write_text(path, "function Configure(Project p) {\n"
                     "    p.Name(\"Keep\");\n"
                     "}\n");
    g_fail_strdup_text = "Keep";
    g_fail_strdup_skip = 1;
    assert(KrtProjectKrtLoad(path) == NULL);
    g_fail_strdup_text = NULL;

    write_text(path, "function Configure(Project p) {\n"
                     "    p.Name(\"MyName\");\n"
                     "    p.Output(\"MyOut\");\n"
                     "}\n");
    g_fail_strdup_text = "MyName";
    g_fail_strdup_skip = 0;
    assert(KrtProjectKrtLoad(path) == NULL);
    g_fail_strdup_text = NULL;

    g_fail_strdup_text = "MyOut";
    g_fail_strdup_skip = 0;
    assert(KrtProjectKrtLoad(path) == NULL);
    g_fail_strdup_text = NULL;
}

static void test_project_krt_expand_oom(void) {
    char path[1024];
    char capture[1024];
    char errors[4096];
    snprintf(path, sizeof(path), "%s/expand.krt", g_workdir);
    snprintf(capture, sizeof(capture), "%s/expand.err", g_workdir);
    const char* source_name = "MissingSourceFileWithUniqueName.krt";
    write_text(path, "function Configure(Project p) {\n"
                     "    p.Name(\"Expand\");\n"
                     "    p.Sources(\"MissingSourceFileWithUniqueName.krt\");\n"
                     "}\n");
    g_fail_malloc_size = (int)strlen(source_name) + 32;
    g_fail_malloc_skip = 1;
    capture_begin(stderr, capture);
    KrtProjectKrtConfig* loaded = KrtProjectKrtLoad(path);
    capture_end(stderr, errors, sizeof(errors));
    g_fail_malloc_size = 0;
    g_fail_malloc_skip = 0;
    assert(loaded == NULL);
    assert(strstr(errors, "out of memory expanding entry") != NULL);

    const char* library_name = "MissingLibraryFileWithUniqueName.kro";
    write_text(path, "function Configure(Project p) {\n"
                     "    p.Name(\"Expand\");\n"
                     "    p.Libraries(\"MissingLibraryFileWithUniqueName.kro\");\n"
                     "}\n");
    g_fail_malloc_size = (int)strlen(library_name) + 32;
    g_fail_malloc_skip = 1;
    capture_begin(stderr, capture);
    loaded = KrtProjectKrtLoad(path);
    capture_end(stderr, errors, sizeof(errors));
    g_fail_malloc_size = 0;
    g_fail_malloc_skip = 0;
    assert(loaded == NULL);
    assert(strstr(errors, "out of memory expanding entry") != NULL);
}

static void test_compiler_optimizer_oom(void) {
    char input_path[1024];
    char output_path[1024];
    char capture[1024];
    snprintf(input_path, sizeof(input_path), "%s/optimizer.krt", g_workdir);
    snprintf(output_path, sizeof(output_path), "%s/optimizer.kro", g_workdir);
    snprintf(capture, sizeof(capture), "%s/optimizer.err", g_workdir);
    write_text(input_path, "int32 main() { return 0; }\n");
    KrtConfig config = {0};
    config.target_type = KRT_TARGET_KRO;
    KrtCompilePipeline* pipeline = KrtCompilePipelineCreate(&config, NULL);
    assert(pipeline);
    pipeline->input_file = KRT_STRDUP(input_path);
    pipeline->output_file = KRT_STRDUP(output_path);
    assert(KrtCompilePipelineReadSource(pipeline));
    assert(KrtCompilePipelinePreprocess(pipeline));
    assert(KrtCompilePipelineLex(pipeline));
    assert(KrtCompilePipelineParse(pipeline));
    assert(KrtCompilePipelineSemantic(pipeline));

    g_fail_optimizer_alloc = 1;
    char errors[4096];
    capture_begin(stderr, capture);
    int generated = KrtCompilePipelineCodegen(pipeline);
    capture_end(stderr, errors, sizeof(errors));
    g_fail_optimizer_alloc = 0;
    assert(generated == 0);
    assert(pipeline->success == 0);
    assert(strstr(errors, "Failed to create IR optimizer") != NULL);
    struct stat info;
    assert(stat(output_path, &info) != 0);
    KrtCompilePipelineDestroy(pipeline);
}

static void test_stdlib_cache_load(void) {
    char directory[1024];
    char library[1024];
    char input_path[1024];
    snprintf(directory, sizeof(directory), "%s/stdlib", g_workdir);
    assert(mkdir(directory, 0700) == 0 || errno == EEXIST);
    snprintf(library, sizeof(library), "%s/Lib.krt", directory);
    snprintf(input_path, sizeof(input_path), "%s/stdlib_main.krt", g_workdir);
    write_text(library, "int32 CachedValue(int32 input) { return 7; }\n");
    write_text(input_path, "int32 main() { return 0; }\n");
    KrtConfig config = {0};
    config.target_type = KRT_TARGET_IR;
    KrtCompilePipeline* pipeline = KrtCompilePipelineCreate(&config, NULL);
    assert(pipeline);
    pipeline->input_file = KRT_STRDUP(input_path);
    assert(KrtCompilePipelineReadSource(pipeline));
    assert(KrtCompilePipelinePreprocess(pipeline));
    assert(KrtCompilePipelineLex(pipeline));
    assert(KrtCompilePipelineParse(pipeline));
    KrtStdlibCacheClear();
    assert(KrtCompilePipelineLoadStandardLibrary(pipeline, directory) == 1);
    assert(KrtStdlibCacheLastError() == NULL);
    assert(pipeline->ast->data.block.statement_count == 2);
    assert(strcmp(pipeline->ast->data.block.statements[1]->data.function_decl.name, "CachedValue") == 0);
    KrtCompilePipelineDestroy(pipeline);
}

static void test_stdlib_scan_truncation(void) {
    char directory[1024];
    snprintf(directory, sizeof(directory), "%s", g_workdir);
    while (strlen(directory) < 1000) {
        size_t length = strlen(directory);
        if (length + 101 >= sizeof(directory)) {
            return;
        }
        directory[length] = '/';
        memset(directory + length + 1, 'd', 100);
        directory[length + 101] = '\0';
        if (mkdir(directory, 0700) != 0 && errno != EEXIST) {
            return;
        }
    }
    size_t length = strlen(directory);
    if (length < 1005 && length + 1 + (1005 - length - 1) < sizeof(directory)) {
        size_t extra = 1005 - length - 1;
        directory[length] = '/';
        memset(directory + length + 1, 'e', extra);
        directory[length + 1 + extra] = '\0';
        if (mkdir(directory, 0700) != 0 && errno != EEXIST) {
            return;
        }
    }
    char library[2048];
    snprintf(library, sizeof(library), "%s/LongLibraryName.krt", directory);
    if (strlen(library) <= 1024) {
        return;
    }
    FILE* file = fopen(library, "wb");
    if (!file) {
        return;
    }
    fputs("int32 CachedValue(int32 input) { return 7; }\n", file);
    fclose(file);

    char input_path[1024];
    char capture[1024];
    char errors[4096];
    snprintf(input_path, sizeof(input_path), "%s/truncation_main.krt", g_workdir);
    snprintf(capture, sizeof(capture), "%s/truncation.err", g_workdir);
    write_text(input_path, "int32 main() { return 0; }\n");
    KrtConfig config = {0};
    config.target_type = KRT_TARGET_IR;
    KrtCompilePipeline* pipeline = KrtCompilePipelineCreate(&config, NULL);
    assert(pipeline);
    pipeline->input_file = KRT_STRDUP(input_path);
    assert(KrtCompilePipelineReadSource(pipeline));
    assert(KrtCompilePipelinePreprocess(pipeline));
    assert(KrtCompilePipelineLex(pipeline));
    assert(KrtCompilePipelineParse(pipeline));
    capture_begin(stderr, capture);
    int loaded = KrtCompilePipelineLoadStandardLibrary(pipeline, directory);
    capture_end(stderr, errors, sizeof(errors));
    assert(loaded == 1);
    assert(pipeline->ast->data.block.statement_count == 1);
    assert(strstr(errors, "标准库文件路径过长") != NULL);
    KrtCompilePipelineDestroy(pipeline);
}

static void test_proj_create_template(void) {
    char exe_dir[1024];
    assert(KrtGetExecutableDirectory(exe_dir, sizeof(exe_dir)) == 0);
    char stdlib_dir[1024];
    char stdlib_file[1024];
    char hidden_dir[1024];
    snprintf(stdlib_dir, sizeof(stdlib_dir), "%s/../stdlib", exe_dir);
    snprintf(hidden_dir, sizeof(hidden_dir), "%s/../stdlib.hidden", exe_dir);
    assert(mkdir(stdlib_dir, 0700) == 0 || errno == EEXIST);
    snprintf(stdlib_file, sizeof(stdlib_file), "%s/Big.krt", stdlib_dir);
    char big[4097];
    memset(big, 'x', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';
    write_text(stdlib_file, big);

    char output_dir[1024];
    snprintf(output_dir, sizeof(output_dir), "%s/template-new", g_workdir);
    KrtProject* project = KrtProjCreate("TemplateProj", KRT_PROJ_TYPE_CONSOLE);
    assert(project);
    assert(KrtProjCreateTemplate(project, output_dir) == 1);
    char main_file[1024];
    char project_file[1024];
    snprintf(main_file, sizeof(main_file), "%s/main.krt", output_dir);
    snprintf(project_file, sizeof(project_file), "%s/project.krt", output_dir);
    struct stat info;
    assert(stat(main_file, &info) == 0);
    assert(stat(project_file, &info) == 0);
    KrtProjDestroy(project);

    snprintf(output_dir, sizeof(output_dir), "%s/template-existing", g_workdir);
    assert(mkdir(output_dir, 0700) == 0);
    project = KrtProjCreate("TemplateProj", KRT_PROJ_TYPE_CONSOLE);
    assert(project);
    assert(KrtProjCreateTemplate(project, output_dir) == 1);
    snprintf(main_file, sizeof(main_file), "%s/main.krt", output_dir);
    assert(stat(main_file, &info) == 0);
    KrtProjDestroy(project);

    assert(rename(stdlib_dir, hidden_dir) == 0);
    snprintf(output_dir, sizeof(output_dir), "%s/template-missing", g_workdir);
    assert(mkdir(output_dir, 0700) == 0);
    project = KrtProjCreate("TemplateProj", KRT_PROJ_TYPE_CONSOLE);
    assert(project);
    assert(KrtProjCreateTemplate(project, output_dir) == 0);
    assert(stat(output_dir, &info) == 0);
    KrtProjDestroy(project);
    assert(rename(hidden_dir, stdlib_dir) == 0);

    snprintf(output_dir, sizeof(output_dir), "%s/template-partial", g_workdir);
    struct rlimit old_limit;
    assert(getrlimit(RLIMIT_FSIZE, &old_limit) == 0);
    struct sigaction old_action;
    struct sigaction ignore_action;
    memset(&ignore_action, 0, sizeof(ignore_action));
    ignore_action.sa_handler = SIG_IGN;
    assert(sigaction(SIGXFSZ, &ignore_action, &old_action) == 0);
    struct rlimit small_limit = old_limit;
    small_limit.rlim_cur = 512;
    assert(setrlimit(RLIMIT_FSIZE, &small_limit) == 0);
    project = KrtProjCreate("TemplateProj", KRT_PROJ_TYPE_CONSOLE);
    assert(project);
    int created = KrtProjCreateTemplate(project, output_dir);
    assert(setrlimit(RLIMIT_FSIZE, &old_limit) == 0);
    assert(sigaction(SIGXFSZ, &old_action, NULL) == 0);
    assert(created == 0);
    assert(stat(output_dir, &info) != 0);
    KrtProjDestroy(project);
}

int main(int argc, char** argv) {
    assert(argc >= 2);
    snprintf(g_workdir, sizeof(g_workdir), "%s", argv[1]);
    const char* valid_kro = argc >= 3 ? argv[2] : NULL;

    test_runtime_object_names();
    test_build_execute_clears_error(valid_kro);
    test_config_validate();
    test_parallel_compiler_overflow();
    test_parallel_compiler_default_platform();
    test_platform_path_join();
    test_task_manager_summary();
    test_project_krt_save_negative_enum();
    test_project_krt_save_write_failure();
    test_project_krt_save_roundtrip();
    test_project_krt_path_truncation();
    test_project_krt_short_circuit();
    test_project_krt_defaults_and_oom();
    test_project_krt_expand_oom();
    test_compiler_optimizer_oom();
    test_stdlib_cache_load();
    test_stdlib_scan_truncation();
    test_proj_create_template();
    printf("W3 driver regressions passed\n");
    return 0;
}
