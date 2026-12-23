#ifndef KRT_CONFIG_MANAGER_H
#define KRT_CONFIG_MANAGER_H

#include "../../Core/Utils/KrtCommon.h"

#ifndef KRT_MAX_PATH
#define KRT_MAX_PATH 1024
#endif

typedef enum { KRT_TARGET_ASM, KRT_TARGET_IR, KRT_TARGET_EXE, KRT_TARGET_KRO, KRT_TARGET_ARM64 } KrtTargetType;

typedef enum { KRT_CONFIG_PLATFORM_WINDOWS, KRT_CONFIG_PLATFORM_LINUX, KRT_CONFIG_PLATFORM_UNKNOWN } KrtPlatformType;

typedef struct {
    const char* entry_point;
} KrtLinkerConfig;

typedef struct {

    KrtTargetType target_type;
    int optimization_level;
    KrtPlatformType platform;
    const char* input_file;
    const char* output_file;

    int show_ir;
    int show_help;
    int create_project;
    int keep_temp_files;
    int max_threads;
    /** Stop after semantic analysis (the `check` command). */
    int check_only;
    /** Native stack size handed to the linker. */
    uint64_t stack_size;
    const char* project_type;

    int color_enabled;
    char temp_asm_file[KRT_MAX_PATH];
    char temp_obj_file[KRT_MAX_PATH];

    char** imported_files;
    int imported_file_count;
    int imported_file_capacity;
} KrtConfig;

/** @brief Allocate a configuration with default target, optimization, platform and stack settings; NULL on OOM. */
KrtConfig* KrtConfigCreate(void);
/** @brief Free a configuration and its imported-file list. */
void KrtConfigDestroy(KrtConfig* config);
/** @brief Record an imported file path (deduplicated); returns false on invalid input or allocation failure. */
bool KrtConfigAddImportedFile(KrtConfig* config, const char* file_path);

/** @brief Validate required configuration fields; returns 1 when valid and 0 otherwise. */
int KrtConfigValidate(KrtConfig* config);

/** @brief Detect the host platform type at compile time. */
KrtPlatformType KrtConfigDetectPlatform(void);
/** @brief Return the static linker configuration for platform, or NULL for an unknown platform. */
const KrtLinkerConfig* KrtConfigGetLinkerConfig(KrtPlatformType platform);
/** @brief Return the default output file name for the configured target; never NULL. */
const char* KrtConfigGetDefaultOutput(KrtConfig* config);
/** @brief Return non-zero when the target type requires a link step. */
int KrtConfigNeedsLinking(KrtConfig* config);

#endif
