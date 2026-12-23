#ifndef KRT_ARKLINK_INTEGRATION_H
#define KRT_ARKLINK_INTEGRATION_H

#include <ArkLink/Arklink.h>
#include "ConfigManager.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct KrtArkLinkContext KrtArkLinkContext;

/** @brief Create an ArkLink session context borrowing config; returns NULL on invalid config or failure. */
KrtArkLinkContext* KrtArkLinkContextCreate(KrtConfig* config);
/** @brief Destroy a context, its session and recorded object paths. */
void KrtArkLinkContextDestroy(KrtArkLinkContext* ctx);
/** @brief Add an object file to the link session; returns 0 on success and -1 on failure. */
int KrtArkLinkAddObjectFile(KrtArkLinkContext* ctx, const char* obj_path);
/** @brief Return the shared NULL-terminated runtime object name table; optionally store the entry count. */
const char* const* KrtArkLinkRuntimeObjectNames(int* count);
/** @brief Add every runtime object present in runtime_dir; returns the count added or -1 on failure. */
int KrtArkLinkAddRuntimeObjects(KrtArkLinkContext* ctx, const char* runtime_dir);
/** @brief Set the link output path; returns 0 on success and -1 on failure. */
int KrtArkLinkSetOutput(KrtArkLinkContext* ctx, const char* output_path);
/** @brief Override the entry point symbol; returns 0 on success and -1 on failure. */
int KrtArkLinkSetEntryPoint(KrtArkLinkContext* ctx, const char* entry_point);
/** @brief Link the session; returns 0 on success and -1 on failure. */
int KrtArkLinkLink(KrtArkLinkContext* ctx);
/** @brief Return the last ArkLink session error, or NULL when unavailable. */
const char* KrtArkLinkGetError(KrtArkLinkContext* ctx);
/** @brief Add project.krt library objects found for config; returns 0 on success and -1 on failure. */
int KrtArkLinkLoadProjectLibraries(KrtArkLinkContext* ctx, KrtConfig* config);
/** @brief Create a context, link obj_files into output_path and destroy it; returns 0 on success and -1 on failure. */
int KrtArkLinkLinkObjects(const char** obj_files, int obj_count, const char* output_path, KrtConfig* config);

#ifdef __cplusplus
}
#endif

#endif
