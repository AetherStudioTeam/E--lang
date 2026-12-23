#ifndef KRT_PROJ_H
#define KRT_PROJ_H

#include "../../Core/Utils/KrtCommon.h"

typedef enum { KRT_PROJ_TYPE_CONSOLE, KRT_PROJ_TYPE_LIBRARY, KRT_PROJ_TYPE_WEB, KRT_PROJ_TYPE_SYSTEM } KrtProjectType;

typedef enum { KRT_PROJ_CONFIG_DEBUG, KRT_PROJ_CONFIG_RELEASE, KRT_PROJ_CONFIG_CUSTOM } KrtProjectConfig;

typedef struct KrtProjectDependency {
    char* name;
    char* version;
    char* path;
    struct KrtProjectDependency* next;
} KrtProjectDependency;

typedef struct KrtProjectItem {
    char* file_path;
    char* item_type;
    struct KrtProjectItem* next;
} KrtProjectItem;

typedef struct KrtProjectPropertyGroup {
    KrtProjectConfig config;
    char* output_path;
    char* intermediate_path;
    char* target_name;
    char* defines;
    char* include_paths;
    int optimize;
    int debug_symbols;
    struct KrtProjectPropertyGroup* next;
} KrtProjectPropertyGroup;

typedef struct KrtProject {
    char* name;
    char* version;
    KrtProjectType type;
    char* root_namespace;
    char* description;

    KrtProjectItem* items;
    KrtProjectDependency* dependencies;
    KrtProjectPropertyGroup* property_groups;

    char* sdk_version;
    char* created_date;
    char* modified_date;

    char* project_root;
} KrtProject;

/** @brief Create a project with default metadata; returns NULL on invalid name or allocation failure. */
KrtProject* KrtProjCreate(const char* name, KrtProjectType type);
/** @brief Destroy a project and all owned items, dependencies and property groups. */
void KrtProjDestroy(KrtProject* project);

/** @brief Append a source item; returns 1 on success and 0 on failure. */
int KrtProjAddFile(KrtProject* project, const char* file_path, const char* item_type);
/** @brief Remove the first item matching file_path; no-op when absent. */
void KrtProjRemoveFile(KrtProject* project, const char* file_path);
/** @brief Prepend a dependency; returns 1 on success and 0 on failure. */
int KrtProjAddDependency(KrtProject* project, const char* name, const char* version, const char* path);

/** @brief Return a newly allocated array of Compile item paths and store the count; caller frees entries and array. */
char** KrtProjGetSourceFiles(KrtProject* project, int* count);
/** @brief Return the output path for config, or NULL when unset; the returned path is owned by the project. */
char* KrtProjGetOutputPath(KrtProject* project, KrtProjectConfig config);
/** @brief Return the intermediate path for config, or NULL when unset; the returned path is owned by the project. */
char* KrtProjGetIntermediatePath(KrtProject* project, KrtProjectConfig config);

/*
 * A generated project.krt always has the form
 *     function Configure(Project p) { p.Name(...); p.Type(...); ... }
 * The `Project p` parameter is accepted for C#-style familiarity; the loader
 * evaluates the call names and does not bind the argument.
 */
/** @brief Write a project template and copy the standard library into output_dir; returns 1 on success and 0 on failure. */
int KrtProjCreateTemplate(KrtProject* project, const char* output_dir);
/** @brief Return the static list of template type names and store the count. */
char** KrtProjGetTemplates(int* count);

#endif
