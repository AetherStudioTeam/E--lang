#ifndef ARKLINK_SESSION_INTERNAL_H
#define ARKLINK_SESSION_INTERNAL_H

#include "Arklink.h"

/* One definition for the public-session implementation and native pipeline. */
typedef struct ArkSessionImport {
    char* module;
    char* symbol;
    int is_function;
} ArkSessionImport;

struct ArkLinkSession {
    ArkLinkTarget target;
    ArkLinkOutputKind output_kind;
    char* output_path;
    char* entry_point;
    ArkSubsystem subsystem;
    uint64_t image_base;
    uint64_t stack_size;
    char** inputs;
    size_t input_count;
    ArkLinkLogger logger;
    void* logger_user_data;
    char error_buffer[1024];
    ArkSessionImport* imports;
    size_t import_count;
};

#endif
