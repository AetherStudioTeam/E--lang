#ifndef KRT_BUILD_SYSTEM_H
#define KRT_BUILD_SYSTEM_H

#include "../Driver/ConfigManager.h"
#include "../Platform/PlatformAbstraction.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    KrtConfig* config;
    KrtPlatform* platform;
    char error_message[256];
} KrtBuildContext;

/** @brief Create a build context borrowing config and platform; returns NULL on allocation failure. */
KrtBuildContext* KrtBuildContextCreate(KrtConfig* config, KrtPlatform* platform);
/** @brief Destroy a build context; the borrowed config and platform are not freed. */
void KrtBuildContextDestroy(KrtBuildContext* ctx);
/** @brief Link input_file (.kro) into output_file; returns 1 on success and 0 on failure with the error stored in ctx. */
int KrtBuildExecute(KrtBuildContext* ctx, const char* input_file, const char* output_file);
/** @brief Return the last build error message, or a generic message when none was recorded. */
const char* KrtBuildGetError(KrtBuildContext* ctx);

#ifdef __cplusplus
}
#endif

#endif
