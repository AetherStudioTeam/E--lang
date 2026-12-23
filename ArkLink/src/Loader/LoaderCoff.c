#include "ArkLink/HostFiles.h"
#include "ArkLink/Loader.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

/* AMD64 COFF has auxiliary symbol records. Relocations refer to file indexes,
 * so translate them explicitly after validating the entire symbol table. */
static uint16_t u16(const uint8_t* p) {
    return (uint16_t)(p[0] | p[1] << 8);
}
static uint32_t u32(const uint8_t* p) {
    return (uint32_t)u16(p) | (uint32_t)u16(p + 2) << 16;
}
static uint64_t u64(const uint8_t* p) {
    return (uint64_t)u32(p) | (uint64_t)u32(p + 4) << 32;
}
static int bounded(size_t size, uint64_t offset, uint64_t count) {
    return offset <= size && count <= size - offset;
}
static char* coff_name(const uint8_t* name, const uint8_t* strings, size_t length, int section) {
    uint32_t offset = 0;
    if (section && name[0] == '/') {
        for (size_t i = 1; i < 8 && name[i]; ++i) {
            if (name[i] < '0' || name[i] > '9' || offset > (UINT32_MAX - 9) / 10) {
                return NULL;
            }
            offset = offset * 10 + (name[i] - '0');
        }
        if (offset < 4) {
            return NULL;
        }
    } else if (!section && u32(name) == 0) {
        offset = u32(name + 4);
    }
    if (offset) {
        if (!strings || offset < 4 || offset >= length) {
            return NULL;
        }
        if (!memchr(strings + offset, 0, length - offset)) {
            return NULL;
        }
        return strdup((const char*)strings + offset);
    }
    char short_name[9];
    memcpy(short_name, name, 8);
    short_name[8] = 0;
    return strdup(short_name);
}

/* GNU PE assemblers put the optional .comm alignment in .drectve rather
 * than the symbol record. Consume exactly that directive; unrelated linker
 * options must not silently disappear. The exponent is a base-two power. */
static int directive_space(uint8_t byte) {
    return byte == 0 || byte == ' ' || byte == '\t' || byte == '\r' || byte == '\n';
}
static ArkLinkResult common_directives(ArkLinkUnit* unit, const uint8_t* data, size_t size) {
    size_t cursor = 0;
    while (cursor < size) {
        while (cursor < size && directive_space(data[cursor])) {
            ++cursor;
        }
        if (cursor == size) {
            break;
        }
        static const char option[] = "-aligncomm:";
        if (size - cursor < sizeof(option) - 1 || memcmp(data + cursor, option, sizeof(option) - 1)) {
            return ARK_LINK_ERR_UNSUPPORTED;
        }
        cursor += sizeof(option) - 1;
        int quoted = cursor < size && data[cursor] == '"';
        if (quoted) {
            ++cursor;
        }
        size_t start = cursor;
        while (cursor < size && data[cursor] &&
               (quoted ? data[cursor] != '"' : data[cursor] != ',' && !directive_space(data[cursor]))) {
            ++cursor;
        }
        size_t length = cursor - start;
        if (!length || cursor == size) {
            return ARK_LINK_ERR_FORMAT;
        }
        if (quoted) {
            if (data[cursor] != '"') {
                return ARK_LINK_ERR_FORMAT;
            }
            ++cursor;
        }
        if (cursor == size || data[cursor++] != ',') {
            return ARK_LINK_ERR_FORMAT;
        }
        unsigned exponent = 0, digits = 0;
        while (cursor < size && data[cursor] >= '0' && data[cursor] <= '9') {
            exponent = exponent * 10 + data[cursor++] - '0';
            if (exponent > 31) {
                return ARK_LINK_ERR_FORMAT;
            }
            ++digits;
        }
        if (!digits || (cursor < size && !directive_space(data[cursor]))) {
            return ARK_LINK_ERR_FORMAT;
        }
        ArkSymbolDesc* target = NULL;
        for (size_t i = 0; i < unit->symbol_count; ++i) {
            ArkSymbolDesc* symbol = &unit->symbols[i];
            if (symbol->name && strlen(symbol->name) == length && !memcmp(symbol->name, data + start, length)) {
                target = symbol;
                break;
            }
        }
        if (!target || !target->common_alignment) {
            return ARK_LINK_ERR_FORMAT;
        }
        uint32_t alignment = (uint32_t)1 << exponent;
        if (alignment > target->common_alignment) {
            target->common_alignment = alignment;
        }
    }
    return ARK_LINK_OK;
}

ArkLinkResult ark_link_load_coff(const char* path, ArkLinkUnit** unit) {
    if (!path || !unit) {
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }
    *unit = NULL;
    FILE* file = ark_file_open_utf8(path, "rb");
    if (!file) {
        return ARK_LINK_ERR_NOT_FOUND;
    }
    if (fseek(file, 0, SEEK_END)) {
        fclose(file);
        return ARK_LINK_ERR_IO;
    }
    long size = ftell(file);
    if (size < 20 || fseek(file, 0, SEEK_SET)) {
        fclose(file);
        return ARK_LINK_ERR_FORMAT;
    }
    ArkLinkUnit* result = ark_link_unit_create(path);
    if (!result) {
        fclose(file);
        return ARK_LINK_ERR_MEMORY;
    }
    result->native_object = 1;
    result->file_data = malloc((size_t)size);
    result->file_size = (size_t)size;
    if (!result->file_data) {
        fclose(file);
        ark_link_unit_destroy(result);
        return ARK_LINK_ERR_MEMORY;
    }
    if (fread(result->file_data, 1, (size_t)size, file) != (size_t)size) {
        fclose(file);
        ark_link_unit_destroy(result);
        return ARK_LINK_ERR_IO;
    }
    fclose(file);
    const uint8_t* data = result->file_data;
    uint32_t sections = u16(data + 2), symbols = u32(data + 12), sym_offset = u32(data + 8);
    uint32_t* section_map = NULL;
    uint32_t* symbol_map = NULL;
    ArkLinkResult status = ARK_LINK_ERR_FORMAT;
    if (u16(data) != 0x8664 || u16(data + 16) != 0 || !sections) {
        goto done;
    }
    result->arch = 0x8664u;
    if (sections > INT16_MAX) {
        status = ARK_LINK_ERR_UNSUPPORTED;
        goto done;
    }
    if (!bounded(size, 20, (uint64_t)sections * 40) || !bounded(size, sym_offset, (uint64_t)symbols * 18)) {
        goto done;
    }
    const uint8_t* strings = NULL;
    size_t string_length = 0;
    if (sym_offset) {
        uint64_t string_offset = (uint64_t)sym_offset + (uint64_t)symbols * 18;
        if (!bounded(size, string_offset, 4)) {
            goto done;
        }
        strings = data + string_offset;
        string_length = u32(strings);
        if (string_length < 4 || !bounded(size, string_offset, string_length)) {
            goto done;
        }
    } else if (symbols) {
        goto done;
    }
    section_map = malloc(sections * sizeof(*section_map));
    symbol_map = malloc((symbols ? symbols : 1) * sizeof(*symbol_map));
    if (!section_map || !symbol_map) {
        status = ARK_LINK_ERR_MEMORY;
        goto done;
    }
    for (uint32_t i = 0; i < sections; ++i) {
        section_map[i] = UINT32_MAX;
    }
    for (uint32_t i = 0; i < symbols; ++i) {
        symbol_map[i] = UINT32_MAX;
    }
    for (uint32_t i = 0; i < sections; ++i) {
        const uint8_t* header = data + 20 + i * 40;
        uint32_t flags = u32(header + 36), raw_size = u32(header + 16), raw_offset = u32(header + 20);
        char* name = coff_name(header, strings, string_length, 1);
        if (!name) {
            goto done;
        }
        if ((flags & 0x1000) || strncmp(name, ".tls", 4) == 0) {
            free(name);
            status = ARK_LINK_ERR_UNSUPPORTED;
            goto done;
        }
        if (!strcmp(name, ".drectve")) {
            free(name);
            if (!bounded(size, raw_offset, raw_size)) {
                goto done;
            }
            continue;
        }
        if (!(flags & 0xe00000e0u) || (flags & 0x800) || (flags & 0x02000000u)) {
            free(name);
            continue;
        }
        if (!(flags & 0x80) && !bounded(size, raw_offset, raw_size)) {
            free(name);
            goto done;
        }
        unsigned alignment_code = (flags >> 20) & 15;
        if (alignment_code == 15) {
            free(name);
            goto done;
        }
        size_t alignment = alignment_code ? (size_t)1 << (alignment_code - 1) : 16;
        uint8_t* bytes = NULL;
        if (raw_size && !(flags & 0x80)) {
            bytes = malloc(raw_size);
            if (!bytes) {
                free(name);
                status = ARK_LINK_ERR_MEMORY;
                goto done;
            }
            memcpy(bytes, data + raw_offset, raw_size);
        }
        ArkSectionDesc desc = {name, bytes, raw_size, alignment, ARK_SECTION_READ};
        if (flags & 0x80000000u) {
            desc.flags |= ARK_SECTION_WRITE;
        }
        if (flags & 0x20000000u) {
            desc.flags |= ARK_SECTION_EXEC;
        }
        ArkLinkSection* section = ark_link_unit_add_section(result, &desc);
        free(name);
        if (!section) {
            free(bytes);
            status = ARK_LINK_ERR_MEMORY;
            goto done;
        }
        section->kind = (flags & 0x80)          ? ARK_SECTION_BSS
                        : (flags & 0x20)        ? ARK_SECTION_CODE
                        : (flags & 0x80000000u) ? ARK_SECTION_DATA
                                                : ARK_SECTION_RODATA;
        section_map[i] = (uint32_t)result->section_count - 1;
    }
    for (uint32_t i = 0; i < symbols;) {
        const uint8_t* record = data + sym_offset + (uint64_t)i * 18;
        uint8_t auxiliary = record[17], storage = record[16];
        int16_t section = (int16_t)u16(record + 12);
        if ((uint64_t)i + 1 + auxiliary > symbols || section > (int32_t)sections || section < -2) {
            goto done;
        }
        if (storage == 105) {
            status = ARK_LINK_ERR_UNSUPPORTED;
            goto done;
        }
        if (section == 0 && u32(record + 8) != 0 && (storage != 2 || (u16(record + 14) & 0x30) == 0x20 || auxiliary)) {
            goto done;
        }
        if ((section >= 0 || section == -1) && (storage == 2 || storage == 3 || storage == 6)) {
            ArkSymbolDesc desc = {0};
            desc.name = coff_name(record, strings, string_length, 0);
            if (!desc.name) {
                goto done;
            }
            desc.value = u32(record + 8);
            desc.binding = storage == 2 ? ARK_BIND_GLOBAL : ARK_BIND_LOCAL;
            desc.type = (u16(record + 14) & 0x30) == 0x20 ? ARK_SYM_FUNC : ARK_SYM_OBJECT;
            if (section == 0 && desc.value) {
                desc.size = (uint32_t)desc.value;
                desc.value = 0;
                desc.common_alignment = 1;
                /* AMD64 COFF does not encode a separate alignment for a
                 * common symbol. Match MSVC/LLD's natural alignment, capped
                 * at 32 bytes, independent of section-table alignment. */
                while (desc.common_alignment < 32 && desc.common_alignment < desc.size) {
                    desc.common_alignment *= 2;
                }
            }
            if (section == -1) {
                desc.is_absolute = 1;
                desc.section_index = 0;
            }
            if (section > 0) {
                uint32_t local = section_map[section - 1];
                if (local == UINT32_MAX) {
                    free((char*)desc.name);
                    i += 1 + auxiliary;
                    continue;
                }
                desc.section_index = (uint16_t)(local + 1);
                if (desc.value > result->sections[local].size) {
                    free((char*)desc.name);
                    goto done;
                }
            }
            symbol_map[i] = (uint32_t)result->symbol_count;
            if (!ark_link_unit_add_symbol(result, &desc)) {
                free((char*)desc.name);
                status = ARK_LINK_ERR_MEMORY;
                goto done;
            }
            free((char*)desc.name);
        }
        i += 1 + auxiliary;
    }
    for (uint32_t i = 0; i < sections; ++i) {
        const uint8_t* header = data + 20 + i * 40;
        char* name = coff_name(header, strings, string_length, 1);
        if (!name) {
            goto done;
        }
        int directives = !strcmp(name, ".drectve");
        free(name);
        if (directives) {
            status = common_directives(result, data + u32(header + 20), u32(header + 16));
            if (status != ARK_LINK_OK) {
                goto done;
            }
            status = ARK_LINK_ERR_FORMAT;
        }
    }
    for (uint32_t i = 0; i < sections; ++i) {
        if (section_map[i] == UINT32_MAX) {
            continue;
        }
        const uint8_t* header = data + 20 + i * 40;
        uint32_t offset = u32(header + 24), count = u16(header + 32), first = 0;
        if (u32(header + 36) & 0x1000000) {
            if (count != 0xffff || !bounded(size, offset, 10)) {
                goto done;
            }
            count = u32(data + offset);
            first = 1;
            if (!count) {
                goto done;
            }
        }
        if (!bounded(size, offset, (uint64_t)count * 10)) {
            goto done;
        }
        ArkLinkSection* section = &result->sections[section_map[i]];
        for (uint32_t j = first; j < count; ++j) {
            const uint8_t* record = data + offset + (uint64_t)j * 10;
            uint16_t type = u16(record + 8);
            uint32_t symbol = u32(record + 4), position = u32(record);
            if (!type) {
                continue;
            }
            if (symbol >= symbols || symbol_map[symbol] == UINT32_MAX) {
                goto done;
            }
            ArkRelocationDesc relocation = {0};
            size_t width = 4;
            switch (type) {
            case 1:
                relocation.type = ARK_RELOC_ABS64;
                width = 8;
                break;
            case 2:
                relocation.type = ARK_RELOC_ADDR32;
                break;
            case 3:
                relocation.type = ARK_RELOC_RVA32;
                break;
            case 4:
            case 5:
            case 6:
            case 7:
            case 8:
            case 9:
                relocation.type = ARK_RELOC_PC32;
                break;
            case 10:
                relocation.type = ARK_RELOC_SECTION16;
                width = 2;
                break;
            case 11:
                relocation.type = ARK_RELOC_SECREL32;
                break;
            default:
                status = ARK_LINK_ERR_UNSUPPORTED;
                goto done;
            }
            if (!section->data || !bounded(section->size, position, width)) {
                goto done;
            }
            const uint8_t* field = section->data + position;
            relocation.offset = position;
            relocation.section_index = section_map[i];
            relocation.sym_idx = symbol_map[symbol];
            relocation.addend = width == 8               ? (int64_t)u64(field)
                                : width == 2             ? u16(field)
                                : type >= 4 && type <= 9 ? (int32_t)u32(field) - (int64_t)(type - 4)
                                                         : u32(field);
            if (!ark_link_section_add_reloc(section, &relocation)) {
                status = ARK_LINK_ERR_MEMORY;
                goto done;
            }
        }
    }
    status = ARK_LINK_OK;
    *unit = result;
done:
    free(section_map);
    free(symbol_map);
    if (status != ARK_LINK_OK) {
        ark_link_unit_destroy(result);
    }
    return status;
}
