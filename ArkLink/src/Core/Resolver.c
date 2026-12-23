#include "ArkLink/Resolver.h"
#include "ArkLink/Context.h"
#include "ArkLink/Backend.h"
#include "ArkLink/NativeAbi.h"
#include "ArkLink/CommonSymbols.h"
#include "NameIndexMap.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int is_import(const ArkResolverSymbol* sym) {
    return !sym->defined && sym->import_module && sym->import_module[0];
}

static int is_export(const ArkResolverSymbol* sym) {
    return sym->defined && (sym->is_export || (!sym->native_object && strcmp(sym->name, "main") == 0));
}

static int is_strong_abi(const char* name) {
    return strncmp(name, "_KRT1$", 6) == 0 || strncmp(name, "_KRT2$", 6) == 0 || strncmp(name, "_KRT3$", 6) == 0 ||
           strncmp(name, "_KRT4$", 6) == 0;
}

static ArkLinkResult merge_symbol(ArkResolverSymbol* existing, const ArkResolverSymbol* incoming) {
    int common = ark_common_merge(existing, incoming);
    if (common) {
        return common > 0 ? ARK_LINK_OK : ARK_LINK_ERR_FORMAT;
    }
    if (existing->defined && incoming->defined && existing->binding == ARK_BIND_GLOBAL &&
        incoming->binding == ARK_BIND_GLOBAL &&
        (existing->native_object || incoming->native_object || is_strong_abi(incoming->name))) {
        /* Legacy KRO libraries can repeat definitions. Native objects and
         * versioned interfaces cannot depend on the order of link inputs. */
        return ARK_LINK_ERR_DUPLICATE_SYMBOL;
    }
    if (is_import(existing) && is_import(incoming) && strcmp(existing->import_module, incoming->import_module) != 0) {
        return ARK_LINK_ERR_DUPLICATE_SYMBOL;
    }
    if ((!existing->defined && (incoming->defined || is_import(incoming))) ||
        (incoming->defined && existing->binding == ARK_BIND_WEAK && incoming->binding == ARK_BIND_GLOBAL)) {
        /* by_name borrows the spelling allocated at the first occurrence. */
        const char* name = existing->name;
        *existing = *incoming;
        existing->name = name;
        existing->name_owned = 1;
    }
    return ARK_LINK_OK;
}

/* Input symbols already have stable indices. Preserve them for relocations,
 * including multiple unnamed locals in the same unit. Only external names
 * participate in lookup, so a local never hides another unit's definition. */
static ArkLinkResult register_symbol(ArkResolverPlan* plan, NameIndexMap* by_name, const ArkSymbolDesc* desc,
                                     uint32_t section_base, int native_object, uint32_t* index) {
    if (!desc->name) {
        return ARK_LINK_ERR_FORMAT;
    }
    ArkResolverSymbol sym = {0};
    sym.name = desc->name;
    sym.binding = desc->binding;
    sym.visibility = desc->visibility;
    sym.defined = desc->section_index != 0 || desc->is_absolute;
    if (desc->is_absolute) {
        sym.section_index = UINT32_MAX;
    } else {
        sym.section_index = desc->section_index != 0 ? section_base + desc->section_index - 1 : 0;
    }
    sym.value = desc->value;
    sym.size = desc->size;
    sym.type = desc->type;
    sym.discarded = desc->discarded;
    sym.import_module = desc->import_module;
    sym.common_alignment = desc->common_alignment;
    sym.native_object = native_object;
    sym.is_export = desc->binding == ARK_BIND_GLOBAL;
    int local = desc->binding == ARK_BIND_LOCAL && (sym.defined || sym.common_alignment || native_object);
    if (!local && nim_lookup(by_name, sym.name, index)) {
        return merge_symbol(&plan->symbols[*index], &sym);
    }
    *index = (uint32_t)plan->symbol_count;
    sym.name = strdup(desc->name);
    if (!sym.name) {
        return ARK_LINK_ERR_MEMORY;
    }
    sym.name_owned = 1;
    plan->symbols[plan->symbol_count++] = sym;
    if (!local && !nim_add(by_name, sym.name, *index)) {
        return ARK_LINK_ERR_MEMORY;
    }
    return ARK_LINK_OK;
}

static ArkLinkResult build_interface(ArkResolverPlan* plan) {
    ArkBackendInput* input = plan->backend_input;
    size_t imports = 0, exports = 0;
    for (size_t i = 0; i < plan->symbol_count; ++i) {
        imports += is_import(&plan->symbols[i]);
        exports += is_export(&plan->symbols[i]);
    }
    if (imports) {
        input->imports = calloc(imports, sizeof(*input->imports));
        if (!input->imports) {
            return ARK_LINK_ERR_MEMORY;
        }
    }
    if (exports) {
        input->exports = calloc(exports, sizeof(*input->exports));
        if (!input->exports) {
            return ARK_LINK_ERR_MEMORY;
        }
        input->export_ordinal_base = 1;
    }
    for (size_t i = 0; i < plan->symbol_count; ++i) {
        const ArkResolverSymbol* sym = &plan->symbols[i];
        if (is_import(sym)) {
            ArkImportEntry* entry = &input->imports[input->import_count++];
            entry->module = strdup(sym->import_module);
            entry->symbol = strdup(sym->name);
            if (!entry->module || !entry->symbol) {
                return ARK_LINK_ERR_MEMORY;
            }
            entry->is_function = sym->type == ARK_SYM_FUNC;
        } else if (is_export(sym)) {
            if (sym->value > UINT32_MAX) {
                return ARK_LINK_ERR_FORMAT;
            }
            ArkExportEntry* entry = &input->exports[input->export_count++];
            entry->name = strdup(sym->name);
            if (!entry->name) {
                return ARK_LINK_ERR_MEMORY;
            }
            entry->ordinal = (uint32_t)input->export_count;
            entry->section_index = sym->section_index;
            entry->offset = (uint32_t)sym->value;
            entry->value = sym->value;
            entry->is_function = sym->type == ARK_SYM_FUNC;
            entry->size = sym->size;
            entry->symbol_type = sym->type;
        }
    }
    return ARK_LINK_OK;
}

static ArkLinkResult choose_entry(ArkResolverPlan* plan, const NameIndexMap* by_name) {
    static const char* const names[] = {"_start", "main", "_ZN4mainEv", "_KrtMainEntry"};
    int found = 0;
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); ++i) {
        uint32_t index;
        const ArkResolverSymbol* entry = NULL;
        if (nim_lookup(by_name, names[i], &index) && plan->symbols[index].defined) {
            entry = &plan->symbols[index];
        } else {
            /* Older KRO producers can mark the startup stub as local. */
            for (size_t j = 0; j < plan->symbol_count; ++j) {
                const ArkResolverSymbol* sym = &plan->symbols[j];
                if (!sym->native_object && sym->defined && strcmp(sym->name, names[i]) == 0) {
                    entry = sym;
                    break;
                }
            }
        }
        if (entry) {
            if (entry->value > UINT32_MAX) {
                return ARK_LINK_ERR_FORMAT;
            }
            plan->backend_input->entry_section = entry->section_index;
            plan->backend_input->entry_offset = (uint32_t)entry->value;
            found = 1;
            break;
        }
    }
    if (!found) {
        plan->backend_input->entry_section = UINT32_MAX;
        plan->backend_input->entry_offset = 0;
    }
    return ARK_LINK_OK;
}

ArkLinkResult ark_resolver_resolve(ArkLinkContext* ctx, ArkLinkUnit* const* units, size_t unit_count,
                                   ArkResolverPlan* out_plan) {
    if (!ctx || !units || !unit_count || !out_plan) {
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }
    memset(out_plan, 0, sizeof(*out_plan));
    ArkLinkResult result = ark_native_abi_validate(ctx, units, unit_count);
    if (result != ARK_LINK_OK) {
        return result;
    }

    /* Count once. Symbol and section addresses must not change after the
     * relocation array starts referring to them. Reserve a final BSS slot
     * for common symbols when needed. */
    size_t symbol_count = 0, section_count = 0, reloc_count = 0;
    for (size_t i = 0; i < unit_count; ++i) {
        const ArkLinkUnit* unit = units[i];
        if (!unit) {
            continue;
        }
        if (unit->symbol_count > UINT32_MAX - symbol_count || unit->section_count >= UINT32_MAX - section_count) {
            return ARK_LINK_ERR_FORMAT;
        }
        symbol_count += unit->symbol_count;
        section_count += unit->section_count;
        for (size_t j = 0; j < unit->section_count; ++j) {
            if (unit->sections[j].reloc_count > SIZE_MAX - reloc_count) {
                return ARK_LINK_ERR_FORMAT;
            }
            reloc_count += unit->sections[j].reloc_count;
        }
    }

    NameIndexMap by_name = {0};
    uint32_t* symbol_indices = NULL;
    ArkBackendInput* input = calloc(1, sizeof(*input));
    if (!input) {
        return ARK_LINK_ERR_MEMORY;
    }
    out_plan->backend_input = input;
    result = ARK_LINK_ERR_MEMORY;
    input->sections = calloc(section_count + 1, sizeof(*input->sections));
    out_plan->symbols = calloc(symbol_count ? symbol_count : 1, sizeof(*out_plan->symbols));
    symbol_indices = calloc(symbol_count ? symbol_count : 1, sizeof(*symbol_indices));
    out_plan->relocs = calloc(reloc_count ? reloc_count : 1, sizeof(*out_plan->relocs));
    if (!input->sections || !out_plan->symbols || !out_plan->relocs || !symbol_indices) {
        goto done;
    }

    size_t ordinal = 0;
    for (size_t i = 0; i < unit_count; ++i) {
        const ArkLinkUnit* unit = units[i];
        if (!unit) {
            continue;
        }
        if (unit->arch) {
            if (input->arch && input->arch != unit->arch) {
                result = ARK_LINK_ERR_FORMAT;
                goto done;
            }
            input->arch = unit->arch;
        }
        for (size_t j = 0; j < unit->symbol_count; ++j) {
            const ArkSymbolDesc* desc = &unit->symbols[j];
            if (desc->section_index > unit->section_count) {
                result = ARK_LINK_ERR_FORMAT;
                goto done;
            }
            result = register_symbol(out_plan, &by_name, desc, (uint32_t)input->section_count, unit->native_object,
                                     &symbol_indices[ordinal++]);
            if (result != ARK_LINK_OK) {
                goto done;
            }
        }
        for (size_t j = 0; j < unit->section_count; ++j) {
            const ArkLinkSection* src = &unit->sections[j];
            ArkSectionBuffer* dst = &input->sections[input->section_count++];
            if (src->alignment > UINT32_MAX) {
                result = ARK_LINK_ERR_FORMAT;
                goto done;
            }
            dst->size = src->size;
            dst->capacity = src->size;
            dst->kind = (int)src->kind;
            dst->flags = src->flags;
            dst->alignment = (uint32_t)src->alignment;
            if (src->size && src->kind != ARK_SECTION_BSS && src->kind != ARK_SECTION_TBSS) {
                if (!src->data) {
                    result = ARK_LINK_ERR_FORMAT;
                    goto done;
                }
                dst->data = malloc(src->size);
                if (!dst->data) {
                    result = ARK_LINK_ERR_MEMORY;
                    goto done;
                }
                memcpy(dst->data, src->data, src->size);
            }
        }
    }

    ArkSectionBuffer* common = &input->sections[section_count];
    result = ark_common_layout(out_plan->symbols, out_plan->symbol_count, (uint32_t)section_count, common);
    if (result != ARK_LINK_OK) {
        goto done;
    }
    if (common->size) {
        ++input->section_count;
    }
    if (!input->section_count) {
        result = ARK_LINK_ERR_FORMAT;
        goto done;
    }
    result = choose_entry(out_plan, &by_name);
    if (result != ARK_LINK_OK) {
        goto done;
    }

    ordinal = 0;
    uint32_t section = 0;
    for (size_t i = 0; i < unit_count; ++i) {
        const ArkLinkUnit* unit = units[i];
        if (!unit) {
            continue;
        }
        for (size_t j = 0; j < unit->section_count; ++j, ++section) {
            const ArkLinkSection* sec = &unit->sections[j];
            for (size_t k = 0; k < sec->reloc_count; ++k) {
                const ArkRelocationDesc* from = &sec->relocs[k];
                if (from->sym_idx >= unit->symbol_count || from->offset > UINT32_MAX) {
                    result = ARK_LINK_ERR_FORMAT;
                    goto done;
                }
                uint32_t target = symbol_indices[ordinal + from->sym_idx];
                const ArkResolverSymbol* sym = &out_plan->symbols[target];
                if (sym->discarded) {
                    char message[512];
                    snprintf(message, sizeof(message), "Symbol '%s' is defined in an unloaded section", sym->name);
                    ark_context_set_error(ctx, message);
                    result = ARK_LINK_ERR_FORMAT;
                    goto done;
                }
                if (!sym->defined && !is_import(sym)) {
                    char message[512];
                    snprintf(message, sizeof(message), "Undefined symbol: %s", sym->name);
                    ark_context_set_error(ctx, message);
                    result = ARK_LINK_ERR_UNRESOLVED_SYMBOL;
                    goto done;
                }
                ArkResolverReloc* reloc = &out_plan->relocs[out_plan->reloc_count++];
                reloc->section = &input->sections[section];
                reloc->section_index = section;
                reloc->original_section_index = (uint32_t)j;
                reloc->offset = (uint32_t)from->offset;
                reloc->type = from->type;
                reloc->addend = from->addend;
                reloc->symbol = sym;
            }
        }
        ordinal += unit->symbol_count;
    }
    input->relocs = out_plan->relocs;
    input->reloc_count = out_plan->reloc_count;
    result = build_interface(out_plan);
done:
    nim_free(&by_name);
    free(symbol_indices);
    if (result != ARK_LINK_OK) {
        ark_resolver_plan_destroy(ctx, out_plan);
    }
    return result;
}

void ark_resolver_plan_destroy(ArkLinkContext* ctx, ArkResolverPlan* plan) {
    (void)ctx;
    if (!plan) {
        return;
    }

    if (plan->symbols) {
        for (size_t i = 0; i < plan->symbol_count; i++) {
            if (plan->symbols[i].name_owned) {
                free((char*)plan->symbols[i].name);
            }
        }
        free(plan->symbols);
        plan->symbols = NULL;
    }

    if (plan->relocs) {
        free(plan->relocs);
        plan->relocs = NULL;
    }

    if (plan->import_modules) {
        free(plan->import_modules);
        plan->import_modules = NULL;
    }

    if (plan->imports) {
        free(plan->imports);
        plan->imports = NULL;
    }

    if (plan->backend_input && plan->backend_input->imports) {
        for (size_t i = 0; i < plan->backend_input->import_count; i++) {
            free((void*)plan->backend_input->imports[i].module);
            free((void*)plan->backend_input->imports[i].symbol);
        }
        free(plan->backend_input->imports);
        plan->backend_input->imports = NULL;
    }

    if (plan->backend_input && plan->backend_input->exports) {
        for (size_t i = 0; i < plan->backend_input->export_count; i++) {
            free((void*)plan->backend_input->exports[i].name);
        }
        free(plan->backend_input->exports);
        plan->backend_input->exports = NULL;
    }

    if (plan->exports) {
        free(plan->exports);
        plan->exports = NULL;
    }

    if (plan->backend_input) {

        if (plan->backend_input->sections) {
            for (size_t i = 0; i < plan->backend_input->section_count; i++) {
                if (plan->backend_input->sections[i].data) {
                    free(plan->backend_input->sections[i].data);
                }
            }
            free(plan->backend_input->sections);
        }
        free(plan->backend_input);
        plan->backend_input = NULL;
    }

    memset(plan, 0, sizeof(ArkResolverPlan));
}
