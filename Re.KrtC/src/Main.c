#include <string.h>
#ifdef _WIN32
#include <windows.h>
#include <io.h>
#include <direct.h>
#include <sys/stat.h>
#include <sys/types.h>
#ifndef ENABLE_VIRTUAL_TERMINAL_PROCESSING
#define ENABLE_VIRTUAL_TERMINAL_PROCESSING 0x0004
#endif
#ifndef S_IFDIR
#define S_IFDIR _S_IFDIR
#endif
#else
#include <strings.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <dirent.h>
#endif
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <time.h>
#include <stdarg.h>
#include "Core/Core.h"
#include "Compiler/Driver/Compiler.h"
#include "Compiler/Compiler.h"
#include "Compiler/Driver/ConfigManager.h"
#include "Compiler/Platform/PlatformAbstraction.h"
#include "Compiler/Pipeline/CompilerPipeline.h"
#include "Compiler/Driver/TaskManager.h"
#include "Compiler/Driver/ConsoleUtils.h"
#include "Version.h"
#include "Compiler/Frontend/Parser/Parser.h"
#include "Compiler/Frontend/Lexer/Tokenizer.h"
#include "Compiler/Driver/Project.h"
#include "Compiler/Driver/ProjectKrt.h"
#include "Compiler/Driver/ParallelCompiler.h"
#include "Compiler/Frontend/Semantic/SemanticAnalyzer.h"
#include "Compiler/Driver/Preprocessor.h"
#include "Compiler/Frontend/Semantic/Generics.h"
#include "Compiler/Driver/ArkLinkIntegration.h"

static const char* project_name_from_type(const char* type) {
    if (!type) {
        return "console";
    }
    if (strcmp(type, "console") == 0) {
        return "console";
    }
    if (strcmp(type, "lib") == 0) {
        return "library";
    }
    if (strcmp(type, "dll") == 0) {
        return "library";
    }
    if (strcmp(type, "library") == 0) {
        return "library";
    }
    if (strcmp(type, "web") == 0) {
        return "web";
    }
    if (strcmp(type, "system") == 0) {
        return "system";
    }
    return "console";
}

static int create_project(const char* name, const char* type) {
    if (type && strcmp(type, "console") != 0 && strcmp(type, "lib") != 0 && strcmp(type, "library") != 0 &&
        strcmp(type, "dll") != 0 && strcmp(type, "web") != 0 && strcmp(type, "system") != 0) {
        KrtError("未知项目类型: %s", type ? type : "(null)");
        return 0;
    }

    KrtProjectType ptype = KRT_PROJ_TYPE_CONSOLE;
    if (type && (strcmp(type, "lib") == 0 || strcmp(type, "library") == 0 || strcmp(type, "dll") == 0)) {
        ptype = KRT_PROJ_TYPE_LIBRARY;
    } else if (type && strcmp(type, "web") == 0) {
        ptype = KRT_PROJ_TYPE_WEB;
    } else if (type && strcmp(type, "system") == 0) {
        ptype = KRT_PROJ_TYPE_SYSTEM;
    }
    KrtProject* project = KrtProjCreate(name, ptype);
    if (!project) {
        KrtError("项目创建失败!");
        return 0;
    }
    int created = KrtProjCreateTemplate(project, name);
    KrtProjDestroy(project);
    if (!created) {
        KrtError("项目创建失败!");
    }
    return created;
}

typedef enum {
    KRT_TARGET_CMD_ASM = 0,
    KRT_TARGET_CMD_IR = 3,
    KRT_TARGET_CMD_EXE = 4,
    KRT_TARGET_CMD_BUILD = 6,
    KRT_TARGET_CMD_CLEAN = 7,
    KRT_TARGET_CMD_CHECK = 8,
    KRT_TARGET_CMD_VERSION = 9,
    KRT_TARGET_CMD_KRO = 10,
    KRT_TARGET_CMD_ARM64 = 11
} KrtCommandTargetType;

#define KRT_MAX_INPUT_FILES 32

typedef struct {
    const char* input_file;
    const char* input_files[KRT_MAX_INPUT_FILES];
    int input_file_count;
    const char* output_file;
    KrtCommandTargetType target_type;
    int show_ir;
    int show_help;
    int create_project;
    int keep_temp_files;
    const char* project_type;
    int optimization_level;
    int max_threads;
} KrtCommandLineOptions;

static void print_usage(const char* program_name) {
    const char* blue = KrtColor(KRT_COL_BLUE);
    const char* gray = KrtColor(KRT_COL_GRAY);
    const char* reset = KrtColor(KRT_COL_RESET);

    KrtPrintf("%s||Kairote Lang 使用说明%s\n", blue, reset);
    KrtPrintf("用法: %s <命令> [参数]\n", program_name ? program_name : "krtc");
    KrtPrintf("%sbuild%s:%s构建%s  clean%s:%s清理\n", blue, gray, blue, blue, gray, blue);
    KrtPrintf("%scheck%s:%s检查%s  help%s:%s帮助信息\n", blue, gray, blue, blue, gray, blue);
    KrtPrintf("%s--keep-temp%s:%s保留临时文件 (.kro)\n", blue, gray, blue);
    KrtPrintf("%s--show-ir%s:%s打印生成的 IR\n", blue, gray, blue);
    KrtPrintf("%s--threads%s:%s项目编译线程数，默认 8\n", blue, gray, blue);
    KrtPrintf("-O0 / -O1 / -O2 / -O3: 优化级别，默认 -O2\n");
    KrtPrintf("\n%s=========== %s其他 %s===========\n", gray, gray, gray);
    KrtPrintf("%starget%s:%s输出类型 %s<%sir%s/%sasm%s/%sexe%s/%skro%s/%sarm64%s>\n", blue, gray, blue, gray, blue,
              gray, blue, gray, blue, gray, blue, gray, blue, gray);
    KrtPrintf("%snew%s:%s创建项目 %s<%s类型%s> <%s项目名%s>\n", blue, gray, blue, gray, blue, gray, blue, gray);
    KrtPrintf("%sversion%s:%s %s\n", blue, gray, blue, KRT_COMPILER_VERSION);
    KrtPrintf("%s", reset);
}

static KrtCommandLineOptions parse_command_line(int argc, char* argv[]) {
    KrtCommandLineOptions options;
    memset(&options, 0, sizeof(options));
    options.target_type = KRT_TARGET_CMD_EXE;
    options.optimization_level = 2;
    options.max_threads = 8;

    if (argc < 2) {
        options.show_help = 1;
        return options;
    }

    for (int i = 1; i < argc; i++) {
        const char* arg = argv[i];

        if (arg[0] == '-' && arg[1] == 'O') {
            if (strlen(arg) != 3 || arg[2] < '0' || arg[2] > '3') {
                KrtError("优化级别必须为 -O0、-O1、-O2 或 -O3");
                exit(1);
            }
            options.optimization_level = arg[2] - '0';
        } else if (strcmp(arg, "help") == 0) {
            options.show_help = 1;
        } else if (strcmp(arg, "--keep-temp") == 0) {
            options.keep_temp_files = 1;
        } else if (strcmp(arg, "new") == 0) {
            if (i + 2 >= argc) {
                KrtError("缺少参数: new <类型> <项目名>");
                exit(1);
            }
            options.create_project = 1;
            options.project_type = argv[++i];
            options.input_file = argv[++i];
        } else if (strcmp(arg, "build") == 0) {
            /* `build <file>` replaces any positional input recorded earlier;
             * positional arguments already collected stay in input_files. */
            if (i + 1 < argc) {
                options.target_type = KRT_TARGET_CMD_BUILD;
                options.input_file = argv[++i];
                if (options.input_file_count >= KRT_MAX_INPUT_FILES) {
                    KrtError("Too many input files (max %d)", KRT_MAX_INPUT_FILES);
                    exit(1);
                }
                options.input_files[options.input_file_count++] = options.input_file;
            } else {
                options.target_type = KRT_TARGET_CMD_BUILD;
                if (KrtPathExists("project.krt")) {
                    if (options.input_file_count >= KRT_MAX_INPUT_FILES) {
                        KrtError("Too many input files (max %d)", KRT_MAX_INPUT_FILES);
                        exit(1);
                    }
                    options.input_file = "project.krt";
                    options.input_files[options.input_file_count++] = options.input_file;
                } else {
                    KrtError("未找到 project.krt，请指定输入文件");
                    exit(1);
                }
            }
        } else if (strcmp(arg, "clean") == 0) {
            options.target_type = KRT_TARGET_CMD_CLEAN;
        } else if (strcmp(arg, "check") == 0) {
            options.target_type = KRT_TARGET_CMD_CHECK;
        } else if (strcmp(arg, "target") == 0) {
            if (i + 1 >= argc) {
                KrtError("缺少参数: target <类型>");
                exit(1);
            }
            const char* target_type = argv[++i];
            if (strcmp(target_type, "asm") == 0) {
                options.target_type = KRT_TARGET_CMD_ASM;
            } else if (strcmp(target_type, "exe") == 0) {
                options.target_type = KRT_TARGET_CMD_EXE;
            } else if (strcmp(target_type, "ir") == 0) {
                options.target_type = KRT_TARGET_CMD_IR;
            } else if (strcmp(target_type, "kro") == 0) {
                options.target_type = KRT_TARGET_CMD_KRO;
            } else if (strcmp(target_type, "arm64") == 0) {
                options.target_type = KRT_TARGET_CMD_ARM64;
            } else {
                KrtError("未知的目标类型 '%s'", target_type);
                exit(1);
            }
        } else if (strcmp(arg, "version") == 0) {
            options.target_type = KRT_TARGET_CMD_VERSION;
        } else if (strcmp(arg, "output") == 0 || strcmp(arg, "-o") == 0) {
            if (i + 1 >= argc) {
                KrtError("缺少参数: output <输出文件>");
                exit(1);
            }
            options.output_file = argv[++i];
        } else if (strcmp(arg, "--show-ir") == 0 || strcmp(arg, "--ir") == 0) {
            options.show_ir = 1;
        } else if (strcmp(arg, "--threads") == 0 || strcmp(arg, "-j") == 0) {
            if (i + 1 >= argc) {
                KrtError("缺少参数: threads <数量>");
                exit(1);
            }
            const char* value = argv[++i];
            char* end = NULL;
            errno = 0;
            long threads = strtol(value, &end, 10);
            if (errno != 0 || end == value || *end != '\0' || threads <= 0 || threads > INT_MAX) {
                KrtError("线程数必须为正整数");
                exit(1);
            }
            options.max_threads = (int)threads;
        } else if (arg[0] == '-') {
            KrtError("未知选项: %s", arg);
            exit(1);
        } else if (options.target_type != KRT_TARGET_CMD_VERSION) {
            /* clean/check accept an optional path; version takes none. */

            if (options.input_file_count < KRT_MAX_INPUT_FILES) {
                options.input_files[options.input_file_count++] = arg;
                if (options.input_file == NULL) {
                    options.input_file = arg;
                }
            } else {
                KrtError("Too many input files (max %d)", KRT_MAX_INPUT_FILES);
                exit(1);
            }
        } else {
            KrtError("未知命令或参数: %s", arg);
            options.show_help = 1;
        }
    }

    return options;
}

typedef struct {
    char** paths;
    int count;
    int capacity;
    int first_temporary;
    char directory[KRT_MAX_PATH];
} KrtLinkInputs;

static bool create_object_directory(KrtLinkInputs* inputs) {
    char path[KRT_MAX_PATH];
#ifdef _WIN32
    char root[KRT_MAX_PATH];
    DWORD size = GetTempPathA(sizeof(root), root);
    if (!size || size >= sizeof(root)) {
        return false;
    }
    for (int attempt = 0;; ++attempt) {
        int n = snprintf(path, sizeof(path), "%skrtc-%lu-%d", root, (unsigned long)GetCurrentProcessId(), attempt);
        if (n < 0 || (size_t)n >= sizeof(path) || attempt >= 128) {
            return false;
        }
        if (_mkdir(path) == 0) {
            break;
        }
        if (errno != EEXIST) {
            return false;
        }
    }
#else
    const char* root = getenv("TMPDIR");
    int n = snprintf(path, sizeof(path), "%s/krtc-XXXXXX", root && root[0] ? root : "/tmp");
    if (n < 0 || (size_t)n >= sizeof(path) || !mkdtemp(path)) {
        return false;
    }
#endif
    inputs->first_temporary = inputs->count;
    memcpy(inputs->directory, path, strlen(path) + 1);
    return true;
}

static void release_link_inputs(KrtLinkInputs* inputs) {
    for (int i = 0; i < inputs->count; ++i) {
        if (inputs->directory[0] && i >= inputs->first_temporary) {
            remove(inputs->paths[i]);
        }
        KRT_FREE(inputs->paths[i]);
    }
    KRT_FREE(inputs->paths);
    if (inputs->directory[0]) {
        KrtRemoveDirectory(inputs->directory);
    }
}

static const char* reserve_object_path(KrtLinkInputs* inputs, const char* source, bool keep) {
    char path[KRT_MAX_PATH];
    int length;
    if (keep) {
        size_t stem = strlen(source);
        if (stem >= 4 && strcmp(source + stem - 4, ".krt") == 0) {
            stem -= 4;
        }
        if (stem >= sizeof(path)) {
            return NULL;
        }
        length = snprintf(path, sizeof(path), "%.*s.kro", (int)stem, source);
    } else {
        if (!inputs->directory[0] && !create_object_directory(inputs)) {
            return NULL;
        }
        length = snprintf(path, sizeof(path), "%s%c%d.kro", inputs->directory, KRT_PATH_SEPARATOR, inputs->count);
    }
    int index = inputs->count;
    if (length < 0 || (size_t)length >= sizeof(path) ||
        !krt_string_list_add(&inputs->paths, &inputs->count, &inputs->capacity, path) || inputs->count == index) {
        return NULL;
    }
    return inputs->paths[index];
}

static bool collect_imports(KrtConfig* config, KrtCompilePipeline* pipeline) {
    int count = 0;
    const char* const* files = KrtCompilePipelineGetImportedFiles(pipeline, &count);
    for (int i = 0; i < count; ++i) {
        if (!KrtConfigAddImportedFile(config, files[i])) {
            return false;
        }
    }
    return true;
}

static bool same_source_file(const char* left, const char* right) {
#ifdef _WIN32
    char a[KRT_MAX_PATH], b[KRT_MAX_PATH];
    return _fullpath(a, left, sizeof(a)) && _fullpath(b, right, sizeof(b)) && _stricmp(a, b) == 0;
#else
    struct stat a, b;
    return stat(left, &a) == 0 && stat(right, &b) == 0 && a.st_dev == b.st_dev && a.st_ino == b.st_ino;
#endif
}

static bool link_objects(KrtConfig* config, KrtPlatform* platform, KrtLinkInputs* inputs, const char* const* sources,
                         int source_count, const char* output) {
    /* Imported modules can themselves register dependencies. */
    for (int i = 0; i < config->imported_file_count; ++i) {
        const char* source = config->imported_files[i];
        bool compiled = false;
        for (int j = 0; j < source_count && !compiled; ++j) {
            compiled = same_source_file(source, sources[j]);
        }
        for (int j = 0; j < i && !compiled; ++j) {
            compiled = same_source_file(source, config->imported_files[j]);
        }
        if (compiled) {
            continue;
        }
        const char* object = reserve_object_path(inputs, source, config->keep_temp_files);
        if (!object) {
            KrtError("Cannot create intermediate output for: %s", source);
            return false;
        }
        KrtCompilePipeline* pipeline = KrtCompilePipelineCreate(config, platform);
        if (!pipeline) {
            return false;
        }
        bool ok = KrtCompilePipelineExecute(pipeline, source, object) && pipeline->compiler &&
                  collect_imports(config, pipeline);
        if (!ok) {
            KrtCompilePipelinePrintErrorReport(pipeline);
        } else if (!pipeline->compiler->has_object_code) {
            if (!config->keep_temp_files) {
                remove(object);
            }
            inputs->count--;
            KRT_FREE(inputs->paths[inputs->count]);
        }
        KrtCompilePipelineDestroy(pipeline);
        if (!ok) {
            KrtError("Failed to compile imported file: %s", source);
            return false;
        }
    }
    for (int i = 0; i < inputs->count; ++i) {
        if (!KrtPlatformPathExists(platform, inputs->paths[i])) {
            KrtError("Missing compiled object: %s", inputs->paths[i]);
            return false;
        }
    }
    return KrtArkLinkLinkObjects((const char**)inputs->paths, inputs->count, output, config) == 0;
}

static bool link_kro_executable(KrtConfig* config, KrtPlatform* platform, KrtCompilePipeline* pipeline,
                                const char* source, const char* object, const char* output) {
    KrtLinkInputs inputs = {0};
    bool ok = krt_string_list_add(&inputs.paths, &inputs.count, &inputs.capacity, object) &&
              collect_imports(config, pipeline) && link_objects(config, platform, &inputs, &source, 1, output);
    KrtTaskReport("link", object, ok ? KRT_TASK_RESULT_EXECUTED : KRT_TASK_RESULT_FAILED, 0.0, KrtGetGlobalTaskStats());
    release_link_inputs(&inputs);
    return ok;
}

static int compiler_output_name(const char* input, const char* suffix, char* output, size_t capacity) {
    char filename[KRT_MAX_PATH];
    if (KrtPathGetFilename(input, filename, sizeof(filename)) != 0 ||
        KrtPathRemoveExtension(filename, output, capacity) != 0) {
        return -1;
    }
    size_t length = strlen(output);
    size_t extra = strlen(suffix);
    if (extra >= capacity - length) {
        KrtError("Output name is too long: %s", input);
        return -1;
    }
    memcpy(output + length, suffix, extra + 1);
    return 0;
}

static int compile_single_file(const char* input_file, const char* output_file, KrtCommandTargetType target_type,
                               int show_ir, int keep_temp, int optimization_level) {
    if (!input_file) {
        KrtError("Input file is empty");
        return 1;
    }

    char default_output[KRT_MAX_PATH];
    if (!output_file || output_file[0] == '\0') {
        if (target_type == KRT_TARGET_CMD_KRO) {
            strcpy(default_output, "output.exe");
            output_file = default_output;
        } else {
            KrtError("Output file is empty");
            return 1;
        }
    }
    KrtConfig* config = KrtConfigCreate();
    if (!config) {
        KrtError("Failed to create config manager");
        return 1;
    }
    config->keep_temp_files = keep_temp;
    config->optimization_level = optimization_level;
    switch (target_type) {
    case KRT_TARGET_CMD_ASM:
        config->target_type = KRT_TARGET_ASM;
        break;
    case KRT_TARGET_CMD_IR:
        config->target_type = KRT_TARGET_IR;
        break;
    case KRT_TARGET_CMD_EXE:
        config->target_type = KRT_TARGET_EXE;
        break;
    case KRT_TARGET_CMD_KRO:
        config->target_type = KRT_TARGET_KRO;
        break;
    case KRT_TARGET_CMD_ARM64:
        config->target_type = KRT_TARGET_ARM64;
        break;
    case KRT_TARGET_CMD_BUILD:
        config->target_type = KRT_TARGET_EXE;
        break;
    case KRT_TARGET_CMD_CLEAN:
        break;
    case KRT_TARGET_CMD_CHECK:
        config->target_type = KRT_TARGET_IR;
        config->check_only = 1;
        break;
    case KRT_TARGET_CMD_VERSION:
        break;
    }

    config->show_ir = show_ir;

    KrtPlatform* platform = KrtPlatformGetCurrent();
    if (!platform) {
        KrtError("Failed to create platform abstraction");
        KrtConfigDestroy(config);
        return 1;
    }

    KrtCompilePipeline* pipeline = KrtCompilePipelineCreate(config, platform);
    if (!pipeline) {
        KrtError("Failed to create compile pipeline");
        KrtConfigDestroy(config);
        KrtPlatformDestroy(platform);
        return 1;
    }

    const char* compile_output = output_file;
    char temp_kro[KRT_MAX_PATH];
    bool generated_temp_kro = false;
    if (target_type == KRT_TARGET_CMD_EXE || target_type == KRT_TARGET_CMD_BUILD || target_type == KRT_TARGET_CMD_KRO ||
        target_type == KRT_TARGET_CMD_ARM64) {
        if (compiler_output_name(input_file, ".kro", temp_kro, sizeof(temp_kro)) != 0) {
            KrtCompilePipelineDestroy(pipeline);
            KrtPlatformDestroy(platform);
            KrtConfigDestroy(config);
            return 1;
        }
        compile_output = temp_kro;
        generated_temp_kro = true;
    }

    int result = KrtCompilePipelineExecute(pipeline, input_file, compile_output);
    double total_duration = pipeline->total_duration;

    if (result) {
        if (target_type == KRT_TARGET_CMD_EXE || target_type == KRT_TARGET_CMD_BUILD) {
            if (pipeline->compiler) {
                KrtCompilerDestroy(pipeline->compiler);
                pipeline->compiler = NULL;
            }

            if (link_kro_executable(config, platform, pipeline, input_file, compile_output, output_file)) {
                KrtTaskReport("build", input_file, KRT_TASK_RESULT_EXECUTED, total_duration, KrtGetGlobalTaskStats());
            } else {
                KrtTaskReport("build", input_file, KRT_TASK_RESULT_FAILED, total_duration, KrtGetGlobalTaskStats());
                result = 0;
            }
        } else if (target_type == KRT_TARGET_CMD_KRO || target_type == KRT_TARGET_CMD_ARM64) {
            if (pipeline->compiler) {
                KrtCompilerDestroy(pipeline->compiler);
                pipeline->compiler = NULL;
            }
            KrtTaskReport("compile", input_file, KRT_TASK_RESULT_EXECUTED, total_duration, KrtGetGlobalTaskStats());

            if (!link_kro_executable(config, platform, pipeline, input_file, compile_output, output_file)) {
                result = 0;
            }
        } else {
            KrtTaskReport("compile", input_file, KRT_TASK_RESULT_EXECUTED, total_duration, KrtGetGlobalTaskStats());
        }
    } else {
        KrtCompilePipelinePrintErrorReport(pipeline);
        KrtTaskReport("compile", input_file, KRT_TASK_RESULT_FAILED, total_duration, KrtGetGlobalTaskStats());
    }

    KrtCompilePipelineDestroy(pipeline);
    KrtPlatformDestroy(platform);
    KrtConfigDestroy(config);
    if (generated_temp_kro && !keep_temp) {
        remove(temp_kro);
    }

    return result ? 0 : 1;
}

typedef struct {
    const char* file_path;
    ASTNode* ast;
    Lexer* lexer;
    Parser* parser;
    char* source;
} ParsedFile;

static int compile_multiple_files(const char** input_files, int input_count, const char* output_file,
                                  KrtCommandTargetType target_type, int show_ir, int keep_temp,
                                  int optimization_level) {
    if (!input_files || input_count <= 0) {
        KrtError("No input files specified");
        return 1;
    }

    if (input_count == 1) {
        return compile_single_file(input_files[0], output_file, target_type, show_ir, keep_temp, optimization_level);
    }

    /* This path links one KRO module per input.  Do not silently turn an
     * unsupported request such as `target ir` into an executable build. */
    if (target_type != KRT_TARGET_CMD_EXE && target_type != KRT_TARGET_CMD_BUILD && target_type != KRT_TARGET_CMD_KRO &&
        target_type != KRT_TARGET_CMD_ARM64) {
        KrtError("Multiple source files support only executable, kro or arm64 targets");
        return 1;
    }

    KrtConfig* config = KrtConfigCreate();
    if (!config) {
        KrtError("Failed to create config");
        return 1;
    }
    config->keep_temp_files = keep_temp;
    config->optimization_level = optimization_level;
    config->target_type = (target_type == KRT_TARGET_CMD_ARM64) ? KRT_TARGET_ARM64 : KRT_TARGET_KRO;
    config->show_ir = show_ir;

    KrtPlatform* platform = KrtPlatformGetCurrent();
    if (!platform) {
        KrtError("Failed to create platform abstraction");
        KrtConfigDestroy(config);
        return 1;
    }

    char default_output[KRT_MAX_PATH];
    if (!output_file || output_file[0] == '\0') {
        char file_base[KRT_MAX_PATH];
        char file_stem[KRT_MAX_PATH];
        if (KrtPathGetFilename(input_files[0], file_base, sizeof(file_base)) != 0 ||
            KrtPathRemoveExtension(file_base, file_stem, sizeof(file_stem)) != 0) {
            KrtError("Default output path is too long");
            KrtConfigDestroy(config);
            KrtPlatformDestroy(platform);
            return 1;
        }
#ifdef _WIN32
        int output_length = snprintf(default_output, sizeof(default_output), "%s.exe", file_stem);
#else
        int output_length = snprintf(default_output, sizeof(default_output), "%s", file_stem);
#endif
        if (output_length < 0 || (size_t)output_length >= sizeof(default_output)) {
            KrtError("Default output path is too long");
            KrtConfigDestroy(config);
            KrtPlatformDestroy(platform);
            return 1;
        }
        output_file = default_output;
    }

    ParsedFile* parsed_files = (ParsedFile*)calloc(input_count, sizeof(ParsedFile));
    if (!parsed_files) {
        KrtError("Failed to allocate memory");
        KrtConfigDestroy(config);
        KrtPlatformDestroy(platform);
        return 1;
    }

    int parsed_count = 0;
    for (int i = 0; i < input_count; i++) {
        FILE* fp = fopen(input_files[i], "rb");
        if (!fp) {
            KrtError("Cannot open file: %s", input_files[i]);
            continue;
        }

        if (fseek(fp, 0, SEEK_END) != 0) {
            KrtError("Cannot seek in file: %s", input_files[i]);
            fclose(fp);
            continue;
        }
        long file_size = ftell(fp);
        if (file_size < 0 || (uintmax_t)file_size >= (uintmax_t)SIZE_MAX || fseek(fp, 0, SEEK_SET) != 0) {
            KrtError("Cannot determine file size: %s", input_files[i]);
            fclose(fp);
            continue;
        }

        char* source = (char*)malloc((size_t)file_size + 1);
        if (!source) {
            KrtError("Cannot allocate memory for source file: %s", input_files[i]);
            fclose(fp);
            continue;
        }

        size_t bytes_read = fread(source, 1, (size_t)file_size, fp);
        if (bytes_read != (size_t)file_size || ferror(fp)) {
            KrtError("Cannot read complete file: %s", input_files[i]);
            free(source);
            fclose(fp);
            continue;
        }
        source[(size_t)file_size] = '\0';
        fclose(fp);

        Lexer* lexer = lexer_create(source);
        if (!lexer) {
            KrtError("Cannot create lexer for file: %s", input_files[i]);
            free(source);
            continue;
        }

        Parser* parser = parser_create(lexer);
        if (!parser) {
            KrtError("Cannot create parser for file: %s", input_files[i]);
            free(source);
            lexer_destroy(lexer);
            continue;
        }

        ASTNode* ast = parser_parse(parser);
        if (!ast) {
            KrtError("Cannot parse file: %s", input_files[i]);
            free(source);
            lexer_destroy(lexer);
            parser_destroy(parser);
            continue;
        }

        parsed_files[parsed_count].file_path = input_files[i];
        parsed_files[parsed_count].ast = ast;
        parsed_files[parsed_count].lexer = lexer;
        parsed_files[parsed_count].parser = parser;
        parsed_files[parsed_count].source = source;
        parsed_count++;
    }

    if (parsed_count == 0) {
        KrtError("All files failed to parse");
        free(parsed_files);
        KrtConfigDestroy(config);
        KrtPlatformDestroy(platform);
        return 1;
    }

    if (parsed_count != input_count) {
        for (int i = 0; i < parsed_count; i++) {
            free(parsed_files[i].source);
            lexer_destroy(parsed_files[i].lexer);
            parser_destroy(parsed_files[i].parser);
        }
        KrtError("Build preparation failed: %d of %d source files parsed", parsed_count, input_count);
        free(parsed_files);
        KrtConfigDestroy(config);
        KrtPlatformDestroy(platform);
        return 1;
    }

    SemanticAnalyzer* shared_analyzer = semantic_analyzer_create();
    if (!shared_analyzer) {
        for (int i = 0; i < parsed_count; i++) {
            free(parsed_files[i].source);
            lexer_destroy(parsed_files[i].lexer);
            parser_destroy(parsed_files[i].parser);
        }
        free(parsed_files);
        KrtConfigDestroy(config);
        KrtPlatformDestroy(platform);
        return 1;
    }

    for (int i = 0; i < parsed_count; i++) {
        /* Make project-local signatures visible independently of command-line
         * file order.  Entries are registered as forward references and are
         * completed when their owning file is analyzed. */
        semantic_analyzer_collect_exports(shared_analyzer, parsed_files[i].ast);
    }

    KrtLinkInputs inputs = {0};
    int success_count = 0;
    for (int i = 0; i < input_count; i++) {
        const char* input_file = input_files[i];
        const char* object = reserve_object_path(&inputs, input_file, keep_temp);
        if (!object) {
            KrtError("Cannot create intermediate output for: %s", input_file);
            break;
        }
        KrtCompilePipeline* pipeline = KrtCompilePipelineCreate(config, platform);
        if (!pipeline) {
            KrtError("Failed to create compiler pipeline for: %s", input_file);
            break;
        }
        semantic_analyzer_set_input_file(shared_analyzer, input_file);
        KrtCompilePipelineSetSemanticAnalyzer(pipeline, shared_analyzer);
        bool ok = KrtCompilePipelineExecute(pipeline, input_file, object) && collect_imports(config, pipeline);
        if (ok) {
            success_count++;
        } else {
            KrtCompilePipelinePrintErrorReport(pipeline);
            KrtError("Failed to compile: %s", input_file);
        }
        KrtCompilePipelineDestroy(pipeline);
    }

    semantic_analyzer_destroy(shared_analyzer);
    for (int i = 0; i < parsed_count; i++) {
        free(parsed_files[i].source);
        lexer_destroy(parsed_files[i].lexer);
        parser_destroy(parsed_files[i].parser);
    }
    free(parsed_files);

    bool ok = false;
    if (success_count != input_count) {
        KrtError("Build failed: %d of %d files compiled; linking cancelled", success_count, input_count);
    } else if (strlen(output_file) >= KRT_MAX_PATH) {
        KrtError("Executable output path is too long");
    } else {
        ok = link_objects(config, platform, &inputs, input_files, input_count, output_file);
        if (ok) {
            KrtPrintf("BUILD SUCCESSFUL: %s -> %s (%d files compiled, %d linked)\n", input_files[0], output_file,
                      success_count, inputs.count);
        } else {
            KrtError("Linking failed");
        }
    }
    release_link_inputs(&inputs);
    KrtConfigDestroy(config);
    KrtPlatformDestroy(platform);
    return ok ? 0 : 1;
}

/* Reserve names against the planned tasks, not leftover objects on disk. */
static bool project_object_path(const ParallelCompiler* compiler, const char* directory, char separator,
                                const char* source, char* output, size_t size) {
    char filename[KRT_MAX_PATH], stem[KRT_MAX_PATH];
    if (KrtPathGetFilename(source, filename, sizeof(filename)) ||
        KrtPathRemoveExtension(filename, stem, sizeof(stem))) {
        return false;
    }
    int length = snprintf(output, size, "%s%c%s.kro", directory, separator, stem);
    int suffix = compiler->task_count;
    while (length >= 0 && (size_t)length < size) {
        bool taken = false;
        for (int i = 0; i < compiler->task_count; i++) {
            const char* other = compiler->tasks[i]->output_file;
#ifdef _WIN32
            taken = _stricmp(output, other) == 0;
#elif defined(__APPLE__)
            taken = strcasecmp(output, other) == 0;
#else
            taken = strcmp(output, other) == 0;
#endif
            if (taken) {
                break;
            }
        }
        if (!taken) {
            return true;
        }
        length = snprintf(output, size, "%s%c%s.%d.kro", directory, separator, stem, suffix++);
    }
    return false;
}

static int build_project_independent(const char* project_file, const char* output_path, int keep_temp,
                                     int optimization_level, int max_threads) {

    KrtPlatform* platform = KrtPlatformGetCurrent();
    if (!platform) {
        KrtError("Failed to create platform abstraction");
        return 1;
    }

    KrtProjectKrtConfig* project = KrtProjectKrtLoad(project_file);
    if (!project) {
        KrtError("无法加载项目文件: %s", project_file);
        KrtPlatformDestroy(platform);
        return 1;
    }

    const char* project_root = (project->base_dir && project->base_dir[0] != '\0') ? project->base_dir : ".";

    KrtConfig* config = KrtConfigCreate();
    if (config) {
        config->keep_temp_files = keep_temp;
        config->optimization_level = optimization_level;
        config->input_file = project_file;
        config->target_type = KRT_TARGET_KRO;
        config->max_threads = max_threads > 0 ? max_threads : 8;
    }
    if (!config) {
        KrtError("Failed to create config");
        KrtProjectKrtDestroy(project);
        KrtPlatformDestroy(platform);
        return 1;
    }

    if (project->source_count == 0) {
        KrtError("项目 '%s' 中没有 sources 定义", project->project_name ? project->project_name : project_file);
        KrtProjectKrtDestroy(project);
        KrtConfigDestroy(config);
        KrtPlatformDestroy(platform);
        return 1;
    }

    ParallelCompiler* parallel_compiler = ParallelCompilerCreate(config->max_threads, config);
    if (!parallel_compiler) {
        KrtError("无法创建并行编译器");
        KrtProjectKrtDestroy(project);
        KrtConfigDestroy(config);
        KrtPlatformDestroy(platform);
        return 1;
    }

    char obj_dir[KRT_MAX_PATH];
    KrtPlatformPathJoin(platform, obj_dir, sizeof(obj_dir), project_root, "obj");
    if (KrtEnsureDirectoryRecursive(obj_dir) != 0) {
        KrtError("无法创建项目对象目录: %s", obj_dir);
        ParallelCompilerDestroy(parallel_compiler);
        KrtProjectKrtDestroy(project);
        KrtConfigDestroy(config);
        KrtPlatformDestroy(platform);
        return 1;
    }

    for (int i = 0; i < project->source_count; i++) {
        const char* src = project->sources[i];
        if (!src || src[0] == '\0') {
            KrtError("项目源列表第 %d 项为空", i);
            ParallelCompilerDestroy(parallel_compiler);
            KrtProjectKrtDestroy(project);
            KrtConfigDestroy(config);
            KrtPlatformDestroy(platform);
            return 1;
        }

        char source_path[KRT_MAX_PATH];
        KrtPlatformPathJoin(platform, source_path, sizeof(source_path), project_root, src);

        if (!KrtPlatformPathExists(platform, source_path)) {
            KrtError("源文件不存在: %s", source_path);
            ParallelCompilerDestroy(parallel_compiler);
            KrtProjectKrtDestroy(project);
            KrtConfigDestroy(config);
            KrtPlatformDestroy(platform);
            return 1;
        }

        char intermediate_obj[KRT_MAX_PATH];
        if (!project_object_path(parallel_compiler, obj_dir, KrtPlatformGetSeparator(platform), source_path,
                                 intermediate_obj, sizeof(intermediate_obj))) {
            KrtError("项目对象路径过长: %s", source_path);
            ParallelCompilerDestroy(parallel_compiler);
            KrtProjectKrtDestroy(project);
            KrtConfigDestroy(config);
            KrtPlatformDestroy(platform);
            return 1;
        }

        if (ParallelCompilerAddFile(parallel_compiler, source_path, intermediate_obj, NULL, KRT_TARGET_KRO, 0) != 0) {
            KrtError("添加编译任务失败: %s", source_path);
            ParallelCompilerDestroy(parallel_compiler);
            KrtProjectKrtDestroy(project);
            KrtConfigDestroy(config);
            KrtPlatformDestroy(platform);
            return 1;
        }
    }

    ParallelCompilerCollectGenericTypes(parallel_compiler);

    int compile_result = ParallelCompilerExecute(parallel_compiler);

    int total_files = 0, succeeded_files = 0, failed_files = 0;
    ParallelCompilerGetStats(parallel_compiler, &total_files, &succeeded_files, &failed_files);

    if (compile_result != 0 || failed_files > 0) {
        KrtError("并行编译失败：result=%d，%d/%d 个文件编译失败", compile_result, failed_files, total_files);
        ParallelCompilerDestroy(parallel_compiler);
        KrtProjectKrtDestroy(project);
        KrtConfigDestroy(config);
        KrtPlatformDestroy(platform);
        return 1;
    }

    const char* out_name =
        (project->output_name && project->output_name[0] != '\0') ? project->output_name : project->project_name;

    if (total_files > 0) {
        char bin_dir[KRT_MAX_PATH];
        char platform_name[32];

        KrtStrlcpy(platform_name, platform->name, sizeof(platform_name));
        for (int i = 0; platform_name[i]; i++) {
            platform_name[i] = tolower((unsigned char)platform_name[i]);
        }

        char bin_subdir[KRT_MAX_PATH];
        snprintf(bin_subdir, sizeof(bin_subdir), "bin%c%s", KrtPlatformGetSeparator(platform), platform_name);

        KrtPlatformPathJoin(platform, bin_dir, sizeof(bin_dir), project_root, bin_subdir);

        if (KrtEnsureDirectoryRecursive(bin_dir) != 0) {
            KrtError("无法创建项目输出目录: %s", bin_dir);
            ParallelCompilerDestroy(parallel_compiler);
            KrtProjectKrtDestroy(project);
            KrtConfigDestroy(config);
            KrtPlatformDestroy(platform);
            return 1;
        }

        char project_output_path[KRT_MAX_PATH];
        char project_filename[KRT_MAX_PATH];
        int written;
        if (platform->type == KRT_CONFIG_PLATFORM_WINDOWS) {
            written = snprintf(project_filename, sizeof(project_filename), "%s.exe", out_name ? out_name : "output");
        } else {
            written = snprintf(project_filename, sizeof(project_filename), "%s", out_name ? out_name : "output");
        }
        if (written < 0 || (size_t)written >= sizeof(project_filename)) {
            KrtError("项目输出文件名过长");
            ParallelCompilerDestroy(parallel_compiler);
            KrtProjectKrtDestroy(project);
            KrtConfigDestroy(config);
            KrtPlatformDestroy(platform);
            return 1;
        }

        if (output_path && output_path[0] != '\0') {
            /* An explicit -o wins over bin/<platform>/<name>. */
            written = snprintf(project_output_path, sizeof(project_output_path), "%s", output_path);
            if (written < 0 || (size_t)written >= sizeof(project_output_path)) {
                KrtError("项目输出路径过长: %s", output_path);
                ParallelCompilerDestroy(parallel_compiler);
                KrtProjectKrtDestroy(project);
                KrtConfigDestroy(config);
                KrtPlatformDestroy(platform);
                return 1;
            }
        } else {
            KrtPlatformPathJoin(platform, project_output_path, sizeof(project_output_path), bin_dir, project_filename);
        }

        if (ParallelCompilerLinkResults(parallel_compiler, project_output_path) != 0) {
            KrtError("链接失败");
            ParallelCompilerDestroy(parallel_compiler);
            KrtProjectKrtDestroy(project);
            KrtConfigDestroy(config);
            KrtPlatformDestroy(platform);
            return 1;
        }
    }

    KrtPlatformDestroy(platform);
    ParallelCompilerDestroy(parallel_compiler);
    KrtProjectKrtDestroy(project);
    KrtConfigDestroy(config);

    return 0;
}

static int compile_project_sources_together(const char** sources, int source_count, const char* object_dir,
                                            const char* output, int keep_temp, int optimization_level) {
#ifdef _WIN32
    long process_id = (long)GetCurrentProcessId();
#else
    long process_id = (long)getpid();
#endif
    char aggregate_path[KRT_MAX_PATH];
    char aggregate_kro[KRT_MAX_PATH];
    int written = snprintf(aggregate_path, sizeof(aggregate_path), "%s%ckrt_project_aggregate_%ld.krt", object_dir,
                           KRT_PATH_SEPARATOR, process_id);
    if (written < 0 || (size_t)written >= sizeof(aggregate_path)) {
        KrtError("合并项目源码路径过长: %s", object_dir);
        return 1;
    }
    written = snprintf(aggregate_kro, sizeof(aggregate_kro), "krt_project_aggregate_%ld.kro", process_id);
    if (written < 0 || (size_t)written >= sizeof(aggregate_kro)) {
        KrtError("合并项目产物路径过长");
        return 1;
    }

    FILE* aggregate = fopen(aggregate_path, "wb");
    if (!aggregate) {
        KrtError("无法创建合并项目源码: %s", aggregate_path);
        return 1;
    }

    int write_failed = 0;
    char buffer[64 * 1024];
    for (int i = 0; i < source_count && !write_failed; i++) {
        FILE* input = fopen(sources[i], "rb");
        if (!input) {
            KrtError("无法读取项目源文件: %s", sources[i]);
            write_failed = 1;
            break;
        }
        if (fprintf(aggregate, "\n// project source: %s\n", sources[i]) < 0) {
            write_failed = 1;
        }
        size_t count;
        while (!write_failed && (count = fread(buffer, 1, sizeof(buffer), input)) != 0) {
            if (fwrite(buffer, 1, count, aggregate) != count) {
                write_failed = 1;
            }
        }
        if (ferror(input)) {
            KrtError("读取项目源文件失败: %s", sources[i]);
            write_failed = 1;
        }
        if (fclose(input) != 0) {
            write_failed = 1;
        }
    }
    if (fclose(aggregate) != 0) {
        write_failed = 1;
    }
    if (write_failed) {
        KrtError("合并项目源码失败");
        KrtDeleteFile(aggregate_path);
        return 1;
    }

    int result = compile_single_file(aggregate_path, output, KRT_TARGET_CMD_EXE, 0, keep_temp, optimization_level);
    KrtDeleteFile(aggregate_path);
    if (!keep_temp) {
        KrtDeleteFile(aggregate_kro);
    }
    return result;
}

static int compare_project_source_paths(const void* left, const void* right) {
    const char* const* a = (const char* const*)left;
    const char* const* b = (const char* const*)right;
    return strcmp(*a, *b);
}

static int build_project(const char* project_file, const char* output_path, int keep_temp, int optimization_level,
                         int max_threads) {
    KrtPlatform* platform = KrtPlatformGetCurrent();
    if (!platform) {
        KrtError("Failed to create platform abstraction");
        return 1;
    }

    KrtProjectKrtConfig* project = KrtProjectKrtLoad(project_file);
    if (!project) {
        KrtError("无法加载项目文件: %s", project_file);
        KrtPlatformDestroy(platform);
        return 1;
    }

    const char* project_root = (project->base_dir && project->base_dir[0] != '\0') ? project->base_dir : ".";

    if (project->source_count == 0) {
        KrtError("项目 '%s' 中没有 sources 定义", project->project_name ? project->project_name : project_file);
        KrtProjectKrtDestroy(project);
        KrtPlatformDestroy(platform);
        return 1;
    }

    if (!project->compile_together) {
        KrtProjectKrtDestroy(project);
        KrtPlatformDestroy(platform);
        return build_project_independent(project_file, output_path, keep_temp, optimization_level, max_threads);
    }

    const char** source_paths = (const char**)calloc((size_t)project->source_count, sizeof(const char*));
    if (!source_paths) {
        KrtError("无法分配项目源文件列表");
        KrtProjectKrtDestroy(project);
        KrtPlatformDestroy(platform);
        return 1;
    }

    for (int i = 0; i < project->source_count; i++) {
        const char* src = project->sources[i];
        if (!src || src[0] == '\0') {
            KrtError("项目源列表第 %d 项为空", i);
            for (int j = 0; j < i; j++) {
                free((void*)source_paths[j]);
            }
            free(source_paths);
            KrtProjectKrtDestroy(project);
            KrtPlatformDestroy(platform);
            return 1;
        }

        char* source_path = (char*)malloc(KRT_MAX_PATH);
        if (!source_path) {
            KrtError("无法分配源文件路径");
            for (int j = 0; j < i; j++) {
                free((void*)source_paths[j]);
            }
            free(source_paths);
            KrtProjectKrtDestroy(project);
            KrtPlatformDestroy(platform);
            return 1;
        }
        KrtPlatformPathJoin(platform, source_path, KRT_MAX_PATH, project_root, src);
        if (!KrtPlatformPathExists(platform, source_path)) {
            KrtError("源文件不存在: %s", source_path);
            free(source_path);
            for (int j = 0; j < i; j++) {
                free((void*)source_paths[j]);
            }
            free(source_paths);
            KrtProjectKrtDestroy(project);
            KrtPlatformDestroy(platform);
            return 1;
        }
        source_paths[i] = source_path;
    }
    qsort(source_paths, (size_t)project->source_count, sizeof(*source_paths), compare_project_source_paths);

    const char* out_name =
        (project->output_name && project->output_name[0] != '\0') ? project->output_name : project->project_name;
    char bin_dir[KRT_MAX_PATH];
    char platform_name[32];
    char bin_subdir[KRT_MAX_PATH];
    char project_output_path[KRT_MAX_PATH];
    char project_filename[KRT_MAX_PATH];
    char obj_dir[KRT_MAX_PATH];
    KrtStrlcpy(platform_name, platform->name, sizeof(platform_name));
    for (int i = 0; platform_name[i]; i++) {
        platform_name[i] = (char)tolower((unsigned char)platform_name[i]);
    }
    snprintf(bin_subdir, sizeof(bin_subdir), "bin%c%s", KrtPlatformGetSeparator(platform), platform_name);
    KrtPlatformPathJoin(platform, bin_dir, sizeof(bin_dir), project_root, bin_subdir);
    if (KrtEnsureDirectoryRecursive(bin_dir) != 0) {
        KrtError("无法创建项目输出目录: %s", bin_dir);
        for (int i = 0; i < project->source_count; i++) {
            free((void*)source_paths[i]);
        }
        free(source_paths);
        KrtProjectKrtDestroy(project);
        KrtPlatformDestroy(platform);
        return 1;
    }
    if (platform->type == KRT_CONFIG_PLATFORM_WINDOWS) {
        int written = snprintf(project_filename, sizeof(project_filename), "%s.exe", out_name ? out_name : "output");
        if (written < 0 || (size_t)written >= sizeof(project_filename)) {
            KrtError("项目输出文件名过长");
            for (int i = 0; i < project->source_count; i++) {
                free((void*)source_paths[i]);
            }
            free(source_paths);
            KrtProjectKrtDestroy(project);
            KrtPlatformDestroy(platform);
            return 1;
        }
    } else if (KrtStrlcpy(project_filename, out_name ? out_name : "output", sizeof(project_filename)) >=
               sizeof(project_filename)) {
        KrtError("项目输出文件名过长");
        for (int i = 0; i < project->source_count; i++) {
            free((void*)source_paths[i]);
        }
        free(source_paths);
        KrtProjectKrtDestroy(project);
        KrtPlatformDestroy(platform);
        return 1;
    }
    if (output_path && output_path[0] != '\0') {
        if (KrtStrlcpy(project_output_path, output_path, sizeof(project_output_path)) >= sizeof(project_output_path)) {
            KrtError("项目输出路径过长: %s", output_path);
            for (int i = 0; i < project->source_count; i++) {
                free((void*)source_paths[i]);
            }
            free(source_paths);
            KrtProjectKrtDestroy(project);
            KrtPlatformDestroy(platform);
            return 1;
        }
    } else {
        KrtPlatformPathJoin(platform, project_output_path, sizeof(project_output_path), bin_dir, project_filename);
    }
    KrtPlatformPathJoin(platform, obj_dir, sizeof(obj_dir), project_root, "obj");
    if (KrtEnsureDirectoryRecursive(obj_dir) != 0) {
        KrtError("无法创建项目对象目录: %s", obj_dir);
        for (int i = 0; i < project->source_count; i++) {
            free((void*)source_paths[i]);
        }
        free(source_paths);
        KrtProjectKrtDestroy(project);
        KrtPlatformDestroy(platform);
        return 1;
    }

    int result = compile_project_sources_together(source_paths, project->source_count, obj_dir, project_output_path,
                                                  keep_temp, optimization_level);
    for (int i = 0; i < project->source_count; i++) {
        free((void*)source_paths[i]);
    }
    free(source_paths);

    KrtPlatformDestroy(platform);
    KrtProjectKrtDestroy(project);
    return result;
}

static int remove_directory_recursive(const char* path) {
    if (!path || path[0] == '\0') {
        return -1;
    }
#ifdef _WIN32
    char search_path[1024];
    int written = snprintf(search_path, sizeof(search_path), "%s\\*", path);
    if (written < 0 || (size_t)written >= sizeof(search_path)) {
        KrtError("Directory path is too long: %s", path);
        return -1;
    }
    WIN32_FIND_DATAA find_data;
    HANDLE find_handle = FindFirstFileA(search_path, &find_data);
    if (find_handle != INVALID_HANDLE_VALUE) {
        do {
            if (strcmp(find_data.cFileName, ".") == 0 || strcmp(find_data.cFileName, "..") == 0) {
                continue;
            }
            char child[1024];
            written = snprintf(child, sizeof(child), "%s\\%s", path, find_data.cFileName);
            if (written < 0 || (size_t)written >= sizeof(child)) {
                KrtError("Directory entry path is too long: %s", find_data.cFileName);
                continue;
            }
            if (find_data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                remove_directory_recursive(child);
            } else {
                DeleteFileA(child);
            }
        } while (FindNextFileA(find_handle, &find_data));
        FindClose(find_handle);
    }
    return RemoveDirectoryA(path) ? 0 : -1;
#else
    DIR* dir = opendir(path);
    if (!dir) {
        return -1;
    }
    struct dirent* entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        char child[KRT_MAX_PATH];
        int written = snprintf(child, sizeof(child), "%s/%s", path, entry->d_name);
        if (written < 0 || (size_t)written >= sizeof(child)) {
            KrtError("Directory entry path is too long: %s", entry->d_name);
            continue;
        }
        struct stat st;
        if (lstat(child, &st) == 0) {
            if (S_ISDIR(st.st_mode)) {
                remove_directory_recursive(child);
            } else {
                unlink(child);
            }
        }
    }
    closedir(dir);
    return rmdir(path);
#endif
}

static bool path_is_directory(const char* path) {
    struct stat st;
    if (!path || stat(path, &st) != 0) {
        return false;
    }
#ifdef _WIN32
    return (st.st_mode & _S_IFDIR) != 0;
#else
    return S_ISDIR(st.st_mode);
#endif
}

static bool is_clean_root_path(const char* path) {
    if (!path || path[0] == '\0') {
        return true;
    }
    if (strcmp(path, "/") == 0 || strcmp(path, "\\") == 0) {
        return true;
    }
    if (path[1] == ':' && path[2] == '\0') {
        return true;
    }
    return false;
}

static int run_clean(const char* path) {
    char root[KRT_MAX_PATH];
    if (path && path[0] != '\0') {
        size_t length = strlen(path);
        if (length >= sizeof(root)) {
            KrtError("清理目录路径过长");
            return 1;
        }
        memcpy(root, path, length + 1);
        bool trailing_separator = false;
        while (length > 0 && (root[length - 1] == '/' || root[length - 1] == '\\')) {
            trailing_separator = true;
            root[--length] = '\0';
        }
        if (!trailing_separator && !path_is_directory(path)) {
            char* directory = KrtGetDirectory(path);
            if (!directory) {
                KrtError("清理目录路径过长");
                return 1;
            }
            size_t directory_length = strlen(directory);
            if (directory_length >= sizeof(root)) {
                KRT_FREE(directory);
                KrtError("清理目录路径过长");
                return 1;
            }
            memcpy(root, directory, directory_length + 1);
            KRT_FREE(directory);
        }
        if (is_clean_root_path(root)) {
            KrtError("拒绝清理根目录或盘符根目录: %s", path);
            return 1;
        }
    } else {
        snprintf(root, sizeof(root), ".");
    }

    char obj_dir[KRT_MAX_PATH];
    char bin_dir[KRT_MAX_PATH];
    if (KrtPathJoin(obj_dir, sizeof(obj_dir), root, "obj") != 0 ||
        KrtPathJoin(bin_dir, sizeof(bin_dir), root, "bin") != 0) {
        KrtError("清理目录路径过长");
        return 1;
    }

    int result = 0;
    if (KrtPathExists(obj_dir) && remove_directory_recursive(obj_dir) != 0) {
        KrtError("无法清理对象目录: %s", obj_dir);
        result = 1;
    }
    if (KrtPathExists(bin_dir) && remove_directory_recursive(bin_dir) != 0) {
        KrtError("无法清理输出目录: %s", bin_dir);
        result = 1;
    }
    return result;
}

static int run_compiler(const char** input_files, int input_count, const char* output_file,
                        KrtCommandTargetType target_type, int show_ir, int keep_temp, int optimization_level,
                        int max_threads) {
    if (!input_files || input_count <= 0) {
        if (target_type == KRT_TARGET_CMD_CLEAN) {
            return run_clean(NULL);
        }
        KrtError("未指定输入文件");
        return 1;
    }

    if (target_type == KRT_TARGET_CMD_CLEAN) {
        return run_clean(input_files[0]);
    }

    int is_project = 0;
    for (int i = 0; i < input_count; i++) {
        const char* slash = strrchr(input_files[i], '/');
        if (!slash) {
            slash = strrchr(input_files[i], '\\');
        }
        const char* base = slash ? slash + 1 : input_files[i];
        if (strcmp(base, "project.krt") == 0) {
            is_project = 1;
            break;
        }
        const char* ext = strrchr(input_files[i], '.');
        if (ext && (strcmp(ext, ".esproj") == 0 || strcmp(ext, ".json") == 0)) {
            is_project = 1;
            break;
        }
    }

    char default_output[KRT_MAX_PATH];
    const char* final_output = output_file ? output_file : default_output;

    memset(default_output, 0, sizeof(default_output));
    if (is_project) {
        // Let Configure() select bin/<platform>/<output> unless -o was supplied.
        return build_project(input_files[0], output_file, keep_temp, optimization_level, max_threads);
    }
    if (!output_file) {
        switch (target_type) {
        case KRT_TARGET_CMD_EXE:
        case KRT_TARGET_CMD_BUILD: {
#ifdef _WIN32
            const char* suffix = ".exe";
#else
            const char* suffix = "";
#endif
            if (compiler_output_name(input_files[0], suffix, default_output, sizeof(default_output)) != 0) {
                return 1;
            }
            break;
        }
        case KRT_TARGET_CMD_IR:
            strncpy(default_output, "output.ir", sizeof(default_output) - 1);
            break;
        case KRT_TARGET_CMD_KRO:
            strncpy(default_output, "output.exe", sizeof(default_output) - 1);
            break;
        case KRT_TARGET_CMD_ARM64:
            strncpy(default_output, "output.kro", sizeof(default_output) - 1);
            break;
        default:
            strncpy(default_output, "output.asm", sizeof(default_output) - 1);
            break;
        }
    }

    if (input_count > 1) {

        return compile_multiple_files(input_files, input_count, final_output, target_type, show_ir, keep_temp,
                                      optimization_level);
    } else {

        return compile_single_file(input_files[0], final_output, target_type, show_ir, keep_temp, optimization_level);
    }
}

int main(int argc, char* argv[]) {
    fflush(stdout);
    KrtConsoleSetColorEnabled(KrtConsoleSupportsColor());
    KrtBuildSummaryReset();

    double total_start = KrtGetTime();

    KrtCommandLineOptions options = parse_command_line(argc, argv);

    if (options.show_help) {
        print_usage(argv[0]);
        return 0;
    }

    if (options.create_project) {
        const char* project_name = (options.input_file && options.input_file[0] != '\0')
                                       ? options.input_file
                                       : project_name_from_type(options.project_type);
        int created = create_project(project_name, options.project_type);
        KrtBuildSummarySetDuration(KrtGetTime() - total_start);
        KrtPrintBuildSummary();
        return created ? 0 : 1;
    }

    if (options.target_type == KRT_TARGET_CMD_VERSION) {
        const char* blue = KrtColor(KRT_COL_BLUE);
        const char* gray = KrtColor(KRT_COL_GRAY);
        const char* reset = KrtColor(KRT_COL_RESET);

        KrtPrintf("%sKairote Lang Compiler Version%s: %s %s (%s %s)\n", blue, reset, KRT_COMPILER_VERSION, gray,
                  __DATE__, __TIME__);
        return 0;
    }

    int result =
        run_compiler(options.input_files, options.input_file_count, options.output_file, options.target_type,
                     options.show_ir, options.keep_temp_files, options.optimization_level, options.max_threads);

    KrtBuildSummarySetDuration(KrtGetTime() - total_start);
    if (result != 0) {
        KrtBuildSummarySetFailed(1);
    }
    KrtPrintBuildSummary();

    return result;
}
