#include "ArkLink/HostFiles.h"
#include "ArkLink/LinkerNative.h"
#include "ArkLink/Arklink.h"
#include "ArkLink/Loader.h"
#include "ArkLink/Resolver.h"
#include "ArkLink/BackendPe.h"
#include "ArkLink/BackendElf.h"
#include "ArkLink/SessionInternal.h"
#include "ArkLink/Debug.h"
#include "ArkLink/ForeignImports.h"
#include "ArkLink/StaticGot.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "ArkLink/ElfFormat.h"

static ArkOutputType native_output_type(ArkLinkOutputKind kind) {
    switch (kind) {
    case ARK_LINK_OUTPUT_EXECUTABLE:
        return ARK_OUTPUT_EXECUTABLE;
    case ARK_LINK_OUTPUT_SHARED_LIBRARY:
        return ARK_OUTPUT_SHARED_LIB;
    case ARK_LINK_OUTPUT_STATIC_LIBRARY:
        return ARK_OUTPUT_OBJECT;
    default:
        return ARK_OUTPUT_EXECUTABLE;
    }
}

static void log_message(struct ArkLinkSession* session, ArkLogLevel level, const char* message) {
    if (session && session->logger) {
        session->logger(level, message, session->logger_user_data);
    }
}

static void report_error(struct ArkLinkSession* session, const char* message) {
    snprintf(session->error_buffer, sizeof(session->error_buffer), "%s", message);
    log_message(session, ARK_LOG_ERROR, session->error_buffer);
}

static void report_context_error(struct ArkLinkSession* session, ArkLinkContext* ctx, const char* fallback) {
    const char* detail = ark_context_error(ctx);
    report_error(session, detail && detail[0] ? detail : fallback);
}

ArkLinkResult arklink_session_link_native(ArkLinkSession* session) {
    if (!session) {
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }
    if (session->input_count == 0) {
        report_error(session, "No input files specified");
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }
    if (session->output_kind == ARK_LINK_OUTPUT_STATIC_LIBRARY) {
        report_error(session, "Archive output is not a native image; use KRO objects");
        return ARK_LINK_ERR_UNSUPPORTED;
    }

    log_message(session, ARK_LOG_INFO, "Loading input files...");

    ArkLinkUnit** units = (ArkLinkUnit**)calloc(session->input_count, sizeof(ArkLinkUnit*));
    if (!units) {
        report_error(session, "Failed to allocate memory for units");
        return ARK_LINK_ERR_MEMORY;
    }

    ArkLoaderOptions loader_opts = {0};
    ArkLoaderDiagnostics diag = {0};

    ArkLinkContext* ctx = ark_context_create(session->target);
    if (!ctx) {
        free(units);
        report_error(session, "Failed to create context");
        return ARK_LINK_ERR_MEMORY;
    }

    for (size_t i = 0; i < session->input_count; i++) {
        ArkLinkResult result = ark_loader_load_unit(ctx, session->inputs[i], &loader_opts, &units[i], &diag);
        if (result != ARK_LINK_OK) {
            char message[1024];
            snprintf(message, sizeof(message), "Failed to load %s: %s", session->inputs[i],
                     diag.message ? diag.message : "Unknown error");
            report_error(session, message);

            for (size_t j = 0; j < i; j++) {
                if (units[j]) {
                    ark_link_unit_destroy(units[j]);
                }
            }
            free(units);
            ark_context_destroy(ctx);
            return result;
        }
    }

    /* Attach library authority to declarations before resolution. Definitions
     * in any input still take precedence over an import declaration. */
    for (size_t i = 0; i < session->input_count; ++i) {
        ArkLinkResult imported = ark_foreign_imports_attach(ctx, units[i]);
        if (imported != ARK_LINK_OK) {
            char fallback[1024];
            snprintf(fallback, sizeof(fallback), "Foreign import attach failed for %s (code %d)", session->inputs[i],
                     imported);
            report_context_error(session, ctx, fallback);
            for (size_t u = 0; u < session->input_count; u++) {
                ark_link_unit_destroy(units[u]);
            }
            free(units);
            ark_context_destroy(ctx);
            return imported;
        }
        for (size_t j = 0; j < units[i]->symbol_count; ++j) {
            ArkSymbolDesc* symbol = &units[i]->symbols[j];
            if (symbol->section_index != 0 || symbol->is_absolute || symbol->discarded || !symbol->name) {
                continue;
            }
            for (size_t k = 0; k < session->import_count; ++k) {
                ArkSessionImport* import = &session->imports[k];
                if (strcmp(import->symbol, symbol->name) != 0) {
                    continue;
                }
                if (symbol->import_module && strcmp(symbol->import_module, import->module) != 0) {
                    char message[1024];
                    snprintf(message, sizeof(message), "Conflicting library import: %s", symbol->name);
                    report_error(session, message);
                    for (size_t u = 0; u < session->input_count; u++) {
                        ark_link_unit_destroy(units[u]);
                    }
                    free(units);
                    ark_context_destroy(ctx);
                    return ARK_LINK_ERR_FORMAT;
                }
                free((void*)symbol->import_module);
                symbol->import_module = strdup(import->module);
                symbol->type = import->is_function ? ARK_SYM_FUNC : ARK_SYM_OBJECT;
                if (!symbol->import_module) {
                    report_error(session, "Failed to allocate import module");
                    for (size_t u = 0; u < session->input_count; ++u) {
                        ark_link_unit_destroy(units[u]);
                    }
                    free(units);
                    ark_context_destroy(ctx);
                    return ARK_LINK_ERR_MEMORY;
                }
            }
        }
    }

    log_message(session, ARK_LOG_INFO, "Resolving symbols...");

    ArkResolverPlan plan = {0};
    ArkLinkResult result = ark_resolver_resolve(ctx, units, session->input_count, &plan);
    if (result != ARK_LINK_OK) {
        char fallback[128];
        snprintf(fallback, sizeof(fallback), "Symbol resolution failed (code %d)", result);
        report_context_error(session, ctx, fallback);

        for (size_t i = 0; i < session->input_count; i++) {
            if (units[i]) {
                ark_link_unit_destroy(units[i]);
            }
        }
        free(units);
        ark_context_destroy(ctx);
        return result;
    }

    if (!plan.backend_input) {
        report_error(session, "Resolver produced no backend input");
        for (size_t i = 0; i < session->input_count; i++) {
            if (units[i]) {
                ark_link_unit_destroy(units[i]);
            }
        }
        free(units);
        ark_context_destroy(ctx);
        return ARK_LINK_ERR_FORMAT;
    }

    if (session->image_base) {
        plan.backend_input->image_base = session->image_base;
    } else if (session->target == ARK_LINK_TARGET_PE) {
        plan.backend_input->image_base = 0x140000000ULL;
    } else {
        plan.backend_input->image_base = 0x400000ULL;
    }

    /* Carry the session configuration through to the backend. */
    plan.backend_input->subsystem = (uint32_t)session->subsystem;
    plan.backend_input->stack_size = session->stack_size;
    plan.backend_input->output_type = native_output_type(session->output_kind);

    if (session->entry_point) {
        int found = 0;
        for (size_t i = 0; i < plan.symbol_count; ++i) {
            ArkResolverSymbol* symbol = &plan.symbols[i];
            if (symbol->defined && symbol->value <= UINT32_MAX && strcmp(symbol->name, session->entry_point) == 0) {
                plan.backend_input->entry_section = symbol->section_index;
                plan.backend_input->entry_offset = (uint32_t)symbol->value;
                found = 1;
                break;
            }
        }
        if (!found) {
            char message[1024];
            snprintf(message, sizeof(message), "Entry symbol not found: %s", session->entry_point);
            report_error(session, message);
            ark_resolver_plan_destroy(ctx, &plan);
            for (size_t u = 0; u < session->input_count; ++u) {
                ark_link_unit_destroy(units[u]);
            }
            free(units);
            ark_context_destroy(ctx);
            return ARK_LINK_ERR_NOT_FOUND;
        }
    } else if (session->output_kind == ARK_LINK_OUTPUT_SHARED_LIBRARY) {
        plan.backend_input->entry_section = UINT32_MAX;
        plan.backend_input->entry_offset = 0;
    } else if (plan.backend_input->entry_section == UINT32_MAX) {
        report_error(session, "Entry symbol not found");
        ark_resolver_plan_destroy(ctx, &plan);
        for (size_t u = 0; u < session->input_count; ++u) {
            ark_link_unit_destroy(units[u]);
        }
        free(units);
        ark_context_destroy(ctx);
        return ARK_LINK_ERR_NOT_FOUND;
    }

    log_message(session, ARK_LOG_INFO, "Linking with backend...");

    ArkBackendOutput output = {0};

    if (session->target == ARK_LINK_TARGET_ELF) {
        result = ark_resolver_static_got(&plan);
        if (result != ARK_LINK_OK) {
            report_error(session, "Invalid static GOT plan");
            ark_resolver_plan_destroy(ctx, &plan);
            for (size_t i = 0; i < session->input_count; ++i) {
                ark_link_unit_destroy(units[i]);
            }
            free(units);
            ark_context_destroy(ctx);
            return result;
        }
    }

    switch (session->target) {
    case ARK_LINK_TARGET_PE:
        result = ark_backend_pe_link(ctx, plan.backend_input, &output);
        break;
    case ARK_LINK_TARGET_ELF:
        result = ark_backend_elf_link(ctx, plan.backend_input, &output);
        break;
    default:
        result = ARK_LINK_ERR_UNSUPPORTED;
        break;
    }
    if (result == ARK_LINK_OK && session->target == ARK_LINK_TARGET_ELF) {
        result = ark_debug_append_elf(units, session->input_count, &output);
    }
    if (result == ARK_LINK_OK && session->target == ARK_LINK_TARGET_PE) {
        result = ark_pe_coalesce_sections(plan.backend_input, &output);
    }
    if (result == ARK_LINK_OK && session->target == ARK_LINK_TARGET_PE) {
        result = ark_pe_append_unwind(units, session->input_count, &output);
    }
    if (result == ARK_LINK_OK && session->target == ARK_LINK_TARGET_PE) {
        result = ark_debug_append_pe(units, session->input_count, &output);
    }

    if (result != ARK_LINK_OK) {
        char fallback[128];
        snprintf(fallback, sizeof(fallback), "Backend linking failed (code %d)", result);
        report_context_error(session, ctx, fallback);
        free(output.data);
        free(output.section_maps);
        ark_resolver_plan_destroy(ctx, &plan);
        for (size_t i = 0; i < session->input_count; i++) {
            if (units[i]) {
                ark_link_unit_destroy(units[i]);
            }
        }
        free(units);
        ark_context_destroy(ctx);
        return result;
    }

    log_message(session, ARK_LOG_INFO, "Writing output file...");

    int executable = session->target == ARK_LINK_TARGET_ELF && session->output_kind == ARK_LINK_OUTPUT_EXECUTABLE;
    if (!ark_file_publish_output_utf8(session->output_path, output.data, output.size, executable)) {
        char message[1024];
        snprintf(message, sizeof(message), "Failed to publish output file: %s", session->output_path);
        report_error(session, message);
        free(output.data);
        free(output.section_maps);
        ark_resolver_plan_destroy(ctx, &plan);
        for (size_t i = 0; i < session->input_count; i++) {
            if (units[i]) {
                ark_link_unit_destroy(units[i]);
            }
        }
        free(units);
        ark_context_destroy(ctx);
        return ARK_LINK_ERR_IO;
    }

    free(output.data);
    free(output.section_maps);
    ark_resolver_plan_destroy(ctx, &plan);

    for (size_t i = 0; i < session->input_count; i++) {
        if (units[i]) {
            ark_link_unit_destroy(units[i]);
        }
    }
    free(units);
    ark_context_destroy(ctx);

    log_message(session, ARK_LOG_INFO, "Link completed successfully");

    return ARK_LINK_OK;
}
