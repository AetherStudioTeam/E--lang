#include "ArkLink/CommonSymbols.h"
#include <stdint.h>
#include <string.h>
#include <stdlib.h>

static int valid_common(const ArkResolverSymbol* symbol) {
    uint32_t alignment = symbol->common_alignment;
    return !alignment || (!(alignment & (alignment - 1)) && symbol->type != ARK_SYM_FUNC);
}

/* The resolver name index borrows the first spelling for its full lifetime. */
static void replace_definition(ArkResolverSymbol* selected, const ArkResolverSymbol* candidate) {
    const char* name = selected->name;
    int owned = selected->name_owned;
    *selected = *candidate;
    selected->name = name;
    selected->name_owned = owned;
}

int ark_common_merge(ArkResolverSymbol* selected, const ArkResolverSymbol* candidate) {
    if (!valid_common(selected) || !valid_common(candidate)) {
        return -1;
    }
    if (!selected->common_alignment && !candidate->common_alignment) {
        return 0;
    }
    if (selected->common_alignment && candidate->common_alignment) {
        if (candidate->size > selected->size) {
            selected->size = candidate->size;
        }
        if (candidate->common_alignment > selected->common_alignment) {
            selected->common_alignment = candidate->common_alignment;
        }
        if (candidate->binding == ARK_BIND_GLOBAL) {
            selected->binding = ARK_BIND_GLOBAL;
        }
        selected->is_export |= candidate->is_export;
        if (candidate->type == ARK_SYM_COMMON) {
            selected->type = ARK_SYM_COMMON;
        }
    } else if (selected->common_alignment) {
        /* A real strong definition wins. A weak definition or an undefined
         * reference does not replace storage promised by a common symbol. */
        if (candidate->defined && candidate->binding != ARK_BIND_WEAK) {
            replace_definition(selected, candidate);
        }
    } else if (!selected->defined || selected->binding == ARK_BIND_WEAK) {
        replace_definition(selected, candidate);
    }
    return 1;
}

ArkLinkResult ark_common_layout(ArkResolverSymbol* symbols, size_t count, uint32_t section_index,
                                ArkSectionBuffer* section) {
    if (!symbols || !section) {
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }
    memset(section, 0, sizeof(*section));
    uint64_t bytes = 0;
    uint32_t alignment = 1;
    /* Validate the complete layout before publishing any symbol definition. */
    for (size_t i = 0; i < count; ++i) {
        ArkResolverSymbol* symbol = &symbols[i];
        if (!valid_common(symbol)) {
            return ARK_LINK_ERR_FORMAT;
        }
        if (!symbol->common_alignment) {
            continue;
        }
        uint32_t required = symbol->common_alignment;
        bytes = (bytes + required - 1) & ~(uint64_t)(required - 1);
        uint32_t storage = symbol->size ? symbol->size : 1;
        if (bytes > UINT32_MAX || storage > UINT32_MAX - bytes) {
            return ARK_LINK_ERR_FORMAT;
        }
        bytes += storage;
        if (required > alignment) {
            alignment = required;
        }
    }
    if (!bytes) {
        return ARK_LINK_OK;
    }
    uint64_t cursor = 0;
    for (size_t i = 0; i < count; ++i) {
        ArkResolverSymbol* symbol = &symbols[i];
        if (!symbol->common_alignment) {
            continue;
        }
        cursor = (cursor + symbol->common_alignment - 1) & ~(uint64_t)(symbol->common_alignment - 1);
        symbol->section_index = section_index;
        symbol->value = (uint32_t)cursor;
        symbol->defined = 1;
        symbol->import_module = NULL;
        cursor += symbol->size ? symbol->size : 1;
    }
    section->size = (size_t)bytes;
    section->kind = ARK_SECTION_BSS;
    section->flags = ARK_SECTION_READ | ARK_SECTION_WRITE;
    section->alignment = alignment;
    return ARK_LINK_OK;
}
