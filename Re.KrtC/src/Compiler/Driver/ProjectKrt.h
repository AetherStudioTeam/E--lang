#ifndef KRT_PROJECT_KRT_H
#define KRT_PROJECT_KRT_H

#include "../../Core/Utils/KrtCommon.h"
#include "Project.h"

typedef struct KrtProjectKrtConfig {
    char* project_name;
    char* output_name;
    KrtProjectType type;
    char** sources;
    int source_count;
    char** libraries;
    int library_count;
    bool compile_together;
    char* base_dir;
} KrtProjectKrtConfig;

/** @brief Parse and evaluate project.krt at path; returns NULL on I/O, parse or evaluation failure. */
KrtProjectKrtConfig* KrtProjectKrtLoad(const char* path);
/** @brief Destroy a loaded project configuration and all owned strings. */
void KrtProjectKrtDestroy(KrtProjectKrtConfig* config);
/** @brief Serialize config to path; returns 0 on success and -1 on failure. */
int KrtProjectKrtSave(const KrtProjectKrtConfig* config, const char* path);
/** @brief Return a newly allocated path to project.krt under base_dir when it exists, else NULL. */
char* KrtProjectKrtResolveProjectFile(const char* base_dir);
/** @brief Return a newly allocated path to the library object when found, else NULL. */
char* KrtProjectKrtFindLibrary(const char* base_dir, const char* lib_name);

#endif
