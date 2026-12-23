#ifndef KRT_PLATFORM_ABSTRACTION_H
#define KRT_PLATFORM_ABSTRACTION_H

#include "../../Core/Utils/KrtCommon.h"
#include "../Driver/ConfigManager.h"

typedef struct KrtPlatform {
    KrtPlatformType type;
    const char* name;

    char path_separator;
    int (*is_absolute_path)(const char* path);
    int (*path_exists)(const char* path);
    int (*is_directory)(const char* path);

    int (*supports_color)(void);
    void (*set_utf8)(void);

    int (*execute_command)(const char* command);
} KrtPlatform;

/** @brief Create a platform abstraction for type; returns NULL for unsupported types or OOM. */
KrtPlatform* KrtPlatformCreate(KrtPlatformType type);
/** @brief Destroy a platform abstraction; NULL is ignored. */
void KrtPlatformDestroy(KrtPlatform* platform);

/** @brief Return the platform path separator, defaulting to '/' for NULL. */
char KrtPlatformGetSeparator(KrtPlatform* platform);
/** @brief Return non-zero when path is absolute on platform. */
int KrtPlatformPathIsAbsolute(KrtPlatform* platform, const char* path);
/** @brief Return non-zero when path exists on platform. */
int KrtPlatformPathExists(KrtPlatform* platform, const char* path);
/** @brief Return non-zero when path exists and is a directory on platform. */
int KrtPlatformPathIsDirectory(KrtPlatform* platform, const char* path);
/** @brief Join base and part into buffer; reports an error when the result is truncated. */
void KrtPlatformPathJoin(KrtPlatform* platform, char* buffer, size_t buffer_size, const char* base, const char* part);

/** @brief Return non-zero when the platform console supports color output. */
int KrtPlatformConsoleSupportsColor(KrtPlatform* platform);
/** @brief Switch the platform console to UTF-8 output when supported. */
void KrtPlatformConsoleSetUtf8(KrtPlatform* platform);

/** @brief Execute command through the platform shell; returns the command exit status or -1. */
int KrtPlatformExecuteCommand(KrtPlatform* platform, const char* command);

/** Return a new abstraction for the host platform. The caller owns the result. */
KrtPlatform* KrtPlatformGetCurrent(void);

#endif
