#include "ArkLink/Arklink.h"
#include "ArkLink/Loader.h"
#include "ArkLink/LinkerNative.h"
#include "ArkLink/SessionInternal.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdbool.h>

/* Keep a running diagnostic instead of overwriting the previous failure. */
static void session_record_error(ArkLinkSession* session, const char* fmt, ...) {
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    size_t len = strlen(session->error_buffer);
    if (len == 0) {
        snprintf(session->error_buffer, sizeof(session->error_buffer), "%s", msg);
        return;
    }
    if (len + 3 < sizeof(session->error_buffer)) {
        strncat(session->error_buffer, " | ", sizeof(session->error_buffer) - len - 1);
        len = strlen(session->error_buffer);
        strncat(session->error_buffer, msg, sizeof(session->error_buffer) - len - 1);
    }
}

ArkLinkSession* arklink_session_create(void) {
    ArkLinkSession* session = (ArkLinkSession*)calloc(1, sizeof(ArkLinkSession));
    if (!session) {
        return NULL;
    }

    session->target = ARK_LINK_TARGET_PE;
    session->output_kind = ARK_LINK_OUTPUT_EXECUTABLE;
    session->subsystem = ARK_SUBSYSTEM_CONSOLE;
    session->stack_size = 0x4000000;

    return session;
}

void arklink_session_destroy(ArkLinkSession* session) {
    if (!session) {
        return;
    }

    free(session->output_path);
    free(session->entry_point);

    for (size_t i = 0; i < session->input_count; i++) {
        free(session->inputs[i]);
    }
    free(session->inputs);
    for (size_t i = 0; i < session->import_count; ++i) {
        free(session->imports[i].module);
        free(session->imports[i].symbol);
    }
    free(session->imports);

    free(session);
}

ArkLinkResult arklink_session_add_import(ArkLinkSession* session, const char* module, const char* symbol,
                                         int is_function) {
    if (!session || !module || !module[0] || !symbol || !symbol[0]) {
        if (session) {
            session_record_error(session, "Invalid import module or symbol");
        }
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }
    for (size_t i = 0; i < session->import_count; ++i) {
        ArkSessionImport* existing = &session->imports[i];
        if (strcmp(existing->symbol, symbol) != 0) {
            continue;
        }
        if (strcmp(existing->module, module) == 0 && existing->is_function == !!is_function) {
            return ARK_LINK_OK;
        }
        session_record_error(session, "Conflicting import for symbol %s", symbol);
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }
    if (session->import_count >= SIZE_MAX / sizeof(ArkSessionImport)) {
        session_record_error(session, "Too many imports");
        return ARK_LINK_ERR_MEMORY;
    }
    char* owned_module = strdup(module);
    char* owned_symbol = strdup(symbol);
    if (!owned_module || !owned_symbol) {
        free(owned_module);
        free(owned_symbol);
        session_record_error(session, "Failed to allocate import name");
        return ARK_LINK_ERR_MEMORY;
    }
    ArkSessionImport* entries = realloc(session->imports, (session->import_count + 1) * sizeof(*entries));
    if (!entries) {
        free(owned_module);
        free(owned_symbol);
        session_record_error(session, "Failed to allocate import table");
        return ARK_LINK_ERR_MEMORY;
    }
    session->imports = entries;
    entries[session->import_count++] = (ArkSessionImport){owned_module, owned_symbol, !!is_function};
    return ARK_LINK_OK;
}

ArkLinkResult arklink_session_set_target(ArkLinkSession* session, ArkLinkTarget target) {
    if (!session) {
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }
    session->target = target;
    return ARK_LINK_OK;
}

ArkLinkResult arklink_session_set_output(ArkLinkSession* session, const char* output_path) {
    if (!session || !output_path) {
        if (session) {
            session_record_error(session, "Invalid output path");
        }
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }

    char* new_path = strdup(output_path);
    if (!new_path) {
        session_record_error(session, "Failed to allocate output path");
        return ARK_LINK_ERR_MEMORY;
    }

    free(session->output_path);
    session->output_path = new_path;
    return ARK_LINK_OK;
}

ArkLinkResult arklink_session_set_output_kind(ArkLinkSession* session, ArkLinkOutputKind kind) {
    if (!session) {
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }
    if (kind < ARK_LINK_OUTPUT_EXECUTABLE || kind > ARK_LINK_OUTPUT_STATIC_LIBRARY) {
        session_record_error(session, "Invalid output kind: %d", (int)kind);
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }
    session->output_kind = kind;
    return ARK_LINK_OK;
}

ArkLinkResult arklink_session_set_entry_point(ArkLinkSession* session, const char* entry_point) {
    if (!session || !entry_point) {
        if (session) {
            session_record_error(session, "Invalid entry point");
        }
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }

    char* new_entry = strdup(entry_point);
    if (!new_entry) {
        session_record_error(session, "Failed to allocate entry point");
        return ARK_LINK_ERR_MEMORY;
    }

    free(session->entry_point);
    session->entry_point = new_entry;
    return ARK_LINK_OK;
}

ArkLinkResult arklink_session_set_subsystem(ArkLinkSession* session, ArkSubsystem subsystem) {
    if (!session) {
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }
    if (subsystem < ARK_SUBSYSTEM_CONSOLE || subsystem > ARK_SUBSYSTEM_WINDOWS) {
        session_record_error(session, "Invalid subsystem: %d", (int)subsystem);
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }
    session->subsystem = subsystem;
    return ARK_LINK_OK;
}

ArkLinkResult arklink_session_set_image_base(ArkLinkSession* session, uint64_t image_base) {
    if (!session) {
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }
    session->image_base = image_base;
    return ARK_LINK_OK;
}

ArkLinkResult arklink_session_set_stack_size(ArkLinkSession* session, uint64_t stack_size) {
    if (!session) {
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }
    if (stack_size == 0) {
        session_record_error(session, "Invalid stack size");
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }
    session->stack_size = stack_size;
    return ARK_LINK_OK;
}

ArkLinkResult arklink_session_add_input(ArkLinkSession* session, const char* path) {
    if (!session || !path) {
        if (session) {
            session_record_error(session, "Invalid input path");
        }
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }
    if (session->input_count >= SIZE_MAX / sizeof(char*)) {
        session_record_error(session, "Too many input files");
        return ARK_LINK_ERR_MEMORY;
    }

    char** new_inputs = (char**)realloc(session->inputs, (session->input_count + 1) * sizeof(char*));
    if (!new_inputs) {
        session_record_error(session, "Failed to allocate input list");
        return ARK_LINK_ERR_MEMORY;
    }

    session->inputs = new_inputs;
    session->inputs[session->input_count] = strdup(path);
    if (!session->inputs[session->input_count]) {
        session_record_error(session, "Failed to allocate input path");
        return ARK_LINK_ERR_MEMORY;
    }

    session->input_count++;
    return ARK_LINK_OK;
}

ArkLinkResult arklink_session_set_logger(ArkLinkSession* session, ArkLinkLogger logger, void* user_data) {
    if (!session) {
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }
    session->logger = logger;
    session->logger_user_data = user_data;
    return ARK_LINK_OK;
}

const char* arklink_session_get_error(ArkLinkSession* session) {
    if (!session) {
        return "Invalid session";
    }
    return session->error_buffer[0] ? session->error_buffer : "Unknown error";
}

static void log_message(ArkLinkSession* session, ArkLogLevel level, const char* message) {
    if (session && session->logger) {
        session->logger(level, message, session->logger_user_data);
    }
}

ArkLinkResult arklink_session_link(ArkLinkSession* session) {
    if (!session) {
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }

    if (session->input_count == 0) {
        session_record_error(session, "No input files specified");
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }

    if (!session->output_path) {
        session_record_error(session, "No output path specified");
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }

    log_message(session, ARK_LOG_INFO, "Starting link process...");

    /* Target is validated once here; the native layer only dispatches. */
    if (session->target != ARK_LINK_TARGET_PE && session->target != ARK_LINK_TARGET_ELF) {
        session_record_error(session, "Unsupported target: %d", session->target);
        return ARK_LINK_ERR_UNSUPPORTED;
    }
    return arklink_session_link_native(session);
}
