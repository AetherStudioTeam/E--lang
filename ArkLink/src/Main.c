#include "ArkLink/Arklink.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#include <wchar.h>
#endif

static void print_usage(const char* program) {
    printf("Usage: %s <input.kro> [more-inputs.kro ...] [-o output] [--target pe|elf|minios] [--shared]\n", program);
    printf("\nOptions:\n");
    printf("  -o <path>  Specify output path (default: a.out)\n");
    printf("  -t, --target pe|elf|minios  Select output format (default: pe; minios is static ELF at 0x400000)\n");
    printf("  --shared  Emit a shared library (ELF .so or PE DLL)\n");
    printf("  --entry SYMBOL  Select the executable entry symbol\n");
    printf("  --import LIBRARY:SYMBOL  Bind a dynamic function import\n");
    printf("  --import-data LIBRARY:SYMBOL  Bind a dynamic data import\n");
    printf("  -h         Show this help\n");
}

static void logger_callback(ArkLogLevel level, const char* message, void* user_data) {
    (void)user_data;

    const char* level_str = "INFO";
    switch (level) {
    case ARK_LOG_ERROR:
        level_str = "ERROR";
        break;
    case ARK_LOG_WARN:
        level_str = "WARN";
        break;
    case ARK_LOG_INFO:
        level_str = "INFO";
        break;
    case ARK_LOG_DEBUG:
        level_str = "DEBUG";
        break;
    }

    printf("[%s] %s\n", level_str, message);
}

static int ark_main(int argc, char** argv) {
    if (argc < 2) {
        print_usage(argv[0]);
        return 1;
    }

    char* input_paths[argc];
    int input_count = 0;
    const char* import_specs[argc];
    int import_functions[argc];
    int import_count = 0;
    int minios_target = 0;
    const char* output_path = "a.out";
    ArkLinkTarget target = ARK_LINK_TARGET_PE;
    ArkLinkOutputKind output_kind = ARK_LINK_OUTPUT_EXECUTABLE;
    const char* entry_point = NULL;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage(argv[0]);
            return 0;
        } else if (strcmp(argv[i], "-o") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "Option -o requires an argument\n");
                return 1;
            }
            output_path = argv[++i];
        } else if (strcmp(argv[i], "-t") == 0 || strcmp(argv[i], "--target") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "Option %s requires an argument\n", argv[i]);
                return 1;
            }
            const char* target_name = argv[++i];
            if (strcmp(target_name, "elf") == 0 || strcmp(target_name, "minios") == 0) {
                target = ARK_LINK_TARGET_ELF;
                minios_target = strcmp(target_name, "minios") == 0;
            } else if (strcmp(target_name, "pe") == 0) {
                target = ARK_LINK_TARGET_PE;
                minios_target = 0;
            } else {
                fprintf(stderr, "Unknown target: %s\n", target_name);
                return 1;
            }
        } else if (strcmp(argv[i], "--shared") == 0) {
            output_kind = ARK_LINK_OUTPUT_SHARED_LIBRARY;
        } else if (strcmp(argv[i], "--entry") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "Option --entry requires an argument\n");
                return 1;
            }
            entry_point = argv[++i];
        } else if (strcmp(argv[i], "--import") == 0 || strcmp(argv[i], "--import-data") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "Option %s requires an argument\n", argv[i]);
                return 1;
            }
            import_functions[import_count] = strcmp(argv[i], "--import") == 0;
            import_specs[import_count++] = argv[++i];
        } else if (argv[i][0] != '-') {
            input_paths[input_count++] = argv[i];
        } else {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            return 1;
        }
    }

    if (input_count == 0) {
        fprintf(stderr, "No input file specified\n");
        print_usage(argv[0]);
        return 1;
    }

    ArkLinkSession* session = arklink_session_create();
    if (!session) {
        fprintf(stderr, "Failed to create linker session\n");
        return 1;
    }

    arklink_session_set_logger(session, logger_callback, NULL);
    arklink_session_set_output_kind(session, output_kind);
    if (minios_target) {
        arklink_session_set_image_base(session, 0x400000ull);
    }
    ArkLinkResult result;
    if (entry_point) {
        result = arklink_session_set_entry_point(session, entry_point);
        if (result != ARK_LINK_OK) {
            fprintf(stderr, "%s\n", arklink_session_get_error(session));
            arklink_session_destroy(session);
            return 1;
        }
    }
    for (int i = 0; i < import_count; ++i) {
        const char* specification = import_specs[i];
        int is_function = import_functions[i];
        const char* delimiter = strrchr(specification, ':');
        if (!delimiter || delimiter == specification || !delimiter[1]) {
            fprintf(stderr, "Expected LIBRARY:SYMBOL after import option\n");
            arklink_session_destroy(session);
            return 1;
        }
        size_t length = (size_t)(delimiter - specification);
        char* module = malloc(length + 1);
        if (!module) {
            arklink_session_destroy(session);
            return 1;
        }
        memcpy(module, specification, length);
        module[length] = 0;
        ArkLinkResult imported = arklink_session_add_import(session, module, delimiter + 1, is_function);
        free(module);
        if (imported != ARK_LINK_OK) {
            fprintf(stderr, "Invalid or conflicting dynamic import: %s\n", specification);
            arklink_session_destroy(session);
            return 1;
        }
    }

    result = arklink_session_set_output(session, output_path);
    if (result != ARK_LINK_OK) {
        fprintf(stderr, "%s\n", arklink_session_get_error(session));
        arklink_session_destroy(session);
        return 1;
    }

    result = arklink_session_set_target(session, target);
    if (result != ARK_LINK_OK) {
        fprintf(stderr, "%s\n", arklink_session_get_error(session));
        arklink_session_destroy(session);
        return 1;
    }

    for (int i = 0; i < input_count; ++i) {
        result = arklink_session_add_input(session, input_paths[i]);
        if (result != ARK_LINK_OK) {
            fprintf(stderr, "%s\n", arklink_session_get_error(session));
            arklink_session_destroy(session);
            return 1;
        }
    }

    result = arklink_session_link(session);
    if (result != ARK_LINK_OK) {
        fprintf(stderr, "%s\n", arklink_session_get_error(session));
        arklink_session_destroy(session);
        return 1;
    }

    printf("Successfully linked: %s\n", output_path);

    arklink_session_destroy(session);
    return 0;
}

#ifdef _WIN32
int wmain(int argc, wchar_t** wide) {
    char** argv = calloc((size_t)argc + 1, sizeof(*argv));
    if (!argv) {
        return 1;
    }
    int ok = 1;
    for (int index = 0; index < argc; ++index) {
        int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide[index], -1, NULL, 0, NULL, NULL);
        if (size <= 0 || (argv[index] = malloc((size_t)size)) == NULL ||
            WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide[index], -1, argv[index], size, NULL, NULL) !=
                size) {
            ok = 0;
            break;
        }
    }
    int result = ok ? ark_main(argc, argv) : 1;
    for (int index = 0; index < argc; ++index) {
        free(argv[index]);
    }
    free(argv);
    return result;
}
#else
int main(int argc, char** argv) {
    return ark_main(argc, argv);
}
#endif
