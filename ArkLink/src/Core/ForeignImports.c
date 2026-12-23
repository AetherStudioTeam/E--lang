#include "ArkLink/ForeignImports.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int bounds(size_t offset, size_t size, size_t total) {
    return offset <= total && size <= total - offset;
}

static uint32_t word(const uint8_t* p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static ArkLinkResult invalid(ArkLinkContext* ctx, const ArkLinkUnit* unit, const char* message) {
    char detail[512];
    snprintf(detail, sizeof(detail), "%s: E_FFI_IMPORT: %s", unit->path ? unit->path : "<object>", message);
    ark_context_set_error(ctx, detail);
    return ARK_LINK_ERR_FORMAT;
}

ArkLinkResult ark_foreign_imports_attach(ArkLinkContext* ctx, ArkLinkUnit* unit) {
    const ArkSymbolDesc* marker = NULL;
    for (size_t i = 0; i < unit->symbol_count; i++) {
        if (unit->symbols[i].name && strcmp(unit->symbols[i].name, "_KRT_FFI1_IMPORTS") == 0) {
            if (marker) {
                return invalid(ctx, unit, "duplicate library import manifest");
            }
            marker = &unit->symbols[i];
        }
    }
    if (!marker) {
        return ARK_LINK_OK;
    }
    if (marker->binding != ARK_BIND_LOCAL || marker->type != ARK_SYM_OBJECT || !marker->section_index ||
        marker->section_index > unit->section_count) {
        return invalid(ctx, unit, "manifest must be a bounded local read-only symbol");
    }
    const ArkLinkSection* section = &unit->sections[marker->section_index - 1];
    size_t size = marker->size;
    if (section->kind != ARK_SECTION_RODATA || !bounds(marker->value, size, section->size) || size < 16) {
        return invalid(ctx, unit, "invalid manifest bounds");
    }
    const uint8_t* data = section->data + marker->value;
    if (word(data) != UINT32_C(0x31504d49) || word(data + 4) != 1 || word(data + 12) != size) {
        return invalid(ctx, unit, "invalid manifest header");
    }
    uint32_t count = word(data + 8);
    if (count > unit->symbol_count || count > (size - 16) / 16) {
        return invalid(ctx, unit, "invalid import count");
    }
    uint8_t* seen = calloc(unit->symbol_count ? unit->symbol_count : 1, 1);
    if (!seen) {
        return ARK_LINK_ERR_MEMORY;
    }
    size_t position = 16;
    ArkLinkResult result = ARK_LINK_OK;
    for (uint32_t i = 0; i < count; i++) {
        if (!bounds(position, 12, size)) {
            result = invalid(ctx, unit, "truncated import record");
            break;
        }
        uint32_t index = word(data + position), kind = word(data + position + 4),
                 library_length = word(data + position + 8);
        position += 12;
        if (!library_length || !bounds(position, library_length, size) || !bounds(position + library_length, 4, size)) {
            result = invalid(ctx, unit, "truncated library name");
            break;
        }
        const uint8_t* library = data + position;
        position += library_length;
        uint32_t name_length = word(data + position);
        position += 4;
        if (!name_length || !bounds(position, name_length, size) || index >= unit->symbol_count || kind != 1 ||
            memchr(library, 0, library_length) || memchr(data + position, 0, name_length)) {
            result = invalid(ctx, unit, "invalid import record");
            break;
        }
        ArkSymbolDesc* symbol = &unit->symbols[index];
        if (symbol->section_index || symbol->binding != ARK_BIND_GLOBAL || symbol->type != ARK_SYM_FUNC ||
            !symbol->name || strlen(symbol->name) != name_length ||
            memcmp(symbol->name, data + position, name_length)) {
            result = invalid(ctx, unit, "import authority disagrees with the undefined function symbol");
            break;
        }
        /* Multiple source namespaces may declare the same external symbol.
           Their authority must be identical; aliases do not add imports. */
        if (seen[index]) {
            if (!symbol->import_module || strlen(symbol->import_module) != library_length ||
                memcmp(symbol->import_module, library, library_length)) {
                result = invalid(ctx, unit, "conflicting library authorities");
                break;
            }
            position += name_length;
            continue;
        }
        char* owned = malloc((size_t)library_length + 1);
        if (!owned) {
            result = ARK_LINK_ERR_MEMORY;
            break;
        }
        memcpy(owned, library, library_length);
        owned[library_length] = 0;
        if (symbol->import_module && strcmp(symbol->import_module, owned)) {
            free(owned);
            result = invalid(ctx, unit, "conflicting library authorities");
            break;
        }
        free((void*)symbol->import_module);
        symbol->import_module = owned;
        seen[index] = 1;
        position += name_length;
    }
    if (result == ARK_LINK_OK && position != size) {
        result = invalid(ctx, unit, "trailing import manifest bytes");
    }
    free(seen);
    return result;
}
