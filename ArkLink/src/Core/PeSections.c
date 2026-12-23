#include "ArkLink/Debug.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint8_t name[8];
    uint32_t rva, size, raw, raw_size, flags, original, group;
} Section;
static uint16_t half(const uint8_t* p) {
    return (uint16_t)p[0] | (uint16_t)p[1] << 8;
}
static uint32_t word(const uint8_t* p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static void put_half(uint8_t* p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
static void put_word(uint8_t* p, uint32_t v) {
    for (unsigned i = 0; i < 4; i++) {
        p[i] = (uint8_t)(v >> (8 * i));
    }
}
static int bounded(size_t offset, size_t size, size_t total) {
    return offset <= total && size <= total - offset;
}
static int compare(const void* a, const void* b) {
    const Section* x = a;
    const Section* y = b;
    return x->rva < y->rva             ? -1
           : x->rva > y->rva           ? 1
           : x->original < y->original ? -1
           : x->original > y->original ? 1
                                       : 0;
}

/* Keep every input's map for relocation/debug consumers while publishing a
 * compact PE section table. RVAs stay unchanged; raw file storage is rebuilt
 * to include the gaps between input ranges within each permission group. */
ArkLinkResult ark_pe_coalesce_sections(const ArkBackendInput* input, ArkBackendOutput* output) {
    if (!input || !output) {
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }
    if (!output->data || output->size < 64 || memcmp(output->data, "MZ", 2)) {
        return ARK_LINK_ERR_FORMAT;
    }
    if (input->reloc_count && !input->relocs) {
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }
    size_t signature = word(output->data + 60);
    if (!bounded(signature, 24, output->size) || memcmp(output->data + signature, "PE\0\0", 4)) {
        return ARK_LINK_ERR_FORMAT;
    }
    size_t optional = signature + 24, table = optional + half(output->data + signature + 20);
    uint16_t count = half(output->data + signature + 6);
    if (!count || count != output->section_count || !bounded(optional, 240, output->size) ||
        half(output->data + optional) != 0x20b || !bounded(table, (size_t)count * 40, output->size) ||
        word(output->data + signature + 12)) {
        return ARK_LINK_ERR_FORMAT;
    }
    uint32_t page = word(output->data + optional + 32), file_align = word(output->data + optional + 36);
    if (!page || (page & (page - 1)) || !file_align || (file_align & (file_align - 1))) {
        return ARK_LINK_ERR_FORMAT;
    }
    Section* sections = calloc(count, sizeof(*sections));
    Section* groups = calloc(count, sizeof(*groups));
    uint32_t* owners = calloc(count, sizeof(*owners));
    if (!sections || !groups || !owners) {
        free(sections);
        free(groups);
        free(owners);
        return ARK_LINK_ERR_MEMORY;
    }
    ArkLinkResult result = ARK_LINK_ERR_FORMAT;
    size_t group_count = 0;
    for (size_t i = 0; i < count; i++) {
        const uint8_t* header = output->data + table + i * 40;
        Section* section = &sections[i];
        memcpy(section->name, header, 8);
        section->size = word(header + 8);
        section->rva = word(header + 12);
        section->raw_size = word(header + 16);
        section->raw = word(header + 20);
        section->flags = word(header + 36);
        section->original = (uint32_t)i;
        if (section->raw_size && !bounded(section->raw, section->raw_size, output->size)) {
            goto done;
        }
        owners[i] = UINT32_MAX;
    }
    qsort(sections, count, sizeof(*sections), compare);
    uint64_t previous_end = 0;
    for (size_t i = 0; i < count; i++) {
        Section* section = &sections[i];
        if (!section->size && !section->raw_size) {
            continue;
        }
        uint64_t virtual_size = section->size > section->raw_size ? section->size : section->raw_size;
        if (section->rva < previous_end || (uint64_t)section->rva + virtual_size > UINT32_MAX) {
            goto done;
        }
        if (!group_count || groups[group_count - 1].flags != section->flags) {
            groups[group_count] = *section;
            group_count++;
        }
        Section* group = &groups[group_count - 1];
        uint64_t displacement = (uint64_t)section->rva - group->rva;
        if (displacement + section->size > UINT32_MAX || displacement + section->raw_size > UINT32_MAX) {
            goto done;
        }
        if (displacement + section->size > group->size) {
            group->size = (uint32_t)(displacement + section->size);
        }
        if (section->raw_size && displacement + section->raw_size > group->raw_size) {
            group->raw_size = (uint32_t)(displacement + section->raw_size);
        }
        section->group = (uint32_t)group_count - 1;
        owners[section->original] = section->group;
        previous_end = ((uint64_t)section->rva + virtual_size + page - 1) & ~(uint64_t)(page - 1);
    }
    if (!group_count || group_count > 92) {
        result = ARK_LINK_ERR_UNSUPPORTED;
        goto done;
    }
    uint64_t headers = ((uint64_t)table + group_count * 40 + file_align - 1) & ~(uint64_t)(file_align - 1);
    uint64_t file_size = headers;
    for (size_t i = 0; i < group_count; i++) {
        uint64_t size = ((uint64_t)groups[i].raw_size + file_align - 1) & ~(uint64_t)(file_align - 1);
        if (file_size > UINT32_MAX || size > UINT32_MAX || file_size + size > UINT32_MAX) {
            goto done;
        }
        groups[i].raw = groups[i].raw_size ? (uint32_t)file_size : 0;
        groups[i].raw_size = (uint32_t)size;
        file_size += size;
    }
    uint8_t* data = calloc(1, (size_t)file_size);
    if (!data) {
        result = ARK_LINK_ERR_MEMORY;
        goto done;
    }
    uint32_t* new_offsets = (uint32_t*)calloc(count, sizeof(*new_offsets));
    if (!new_offsets) {
        free(data);
        result = ARK_LINK_ERR_MEMORY;
        goto done;
    }
    for (size_t i = 0; i < count; i++) {
        new_offsets[i] = output->section_maps[i].file_offset;
    }
    memcpy(data, output->data, table);
    put_half(data + signature + 6, (uint16_t)group_count);
    put_word(data + optional + 60, (uint32_t)headers);
    uint64_t code = 0, initialized = 0, uninitialized = 0;
    for (size_t i = 0; i < group_count; i++) {
        Section* group = &groups[i];
        uint8_t* header = data + table + i * 40;
        memcpy(header, group->name, 8);
        put_word(header + 8, group->size);
        put_word(header + 12, group->rva);
        put_word(header + 16, group->raw_size);
        put_word(header + 20, group->raw);
        put_word(header + 36, group->flags);
        if (group->flags & 0x20) {
            code += group->raw_size;
        } else if (group->flags & 0x80) {
            uninitialized += group->size;
        } else {
            initialized += group->raw_size;
        }
    }
    if (code > UINT32_MAX || initialized > UINT32_MAX || uninitialized > UINT32_MAX) {
        free(new_offsets);
        free(data);
        goto done;
    }
    put_word(data + optional + 4, (uint32_t)code);
    put_word(data + optional + 8, (uint32_t)initialized);
    put_word(data + optional + 12, (uint32_t)uninitialized);
    for (size_t i = 0; i < count; i++) {
        Section* section = &sections[i];
        if (owners[section->original] == UINT32_MAX) {
            continue;
        }
        Section* group = &groups[section->group];
        uint64_t destination = (uint64_t)group->raw + section->rva - group->rva;
        if (section->raw_size) {
            memcpy(data + destination, output->data + section->raw, section->raw_size);
        }
        new_offsets[section->original] = section->raw_size ? (uint32_t)destination : 0;
    }
    for (size_t i = 0; i < input->reloc_count; i++) {
        const ArkResolverReloc* relocation = &input->relocs[i];
        if (relocation->type != ARK_RELOC_SECTION16 && relocation->type != ARK_RELOC_SECREL32) {
            continue;
        }
        if (relocation->section_index >= output->section_count) {
            free(new_offsets);
            free(data);
            goto done;
        }
        if (!relocation->symbol || relocation->symbol->section_index >= count ||
            owners[relocation->symbol->section_index] == UINT32_MAX) {
            free(new_offsets);
            free(data);
            goto done;
        }
        uint32_t owner = owners[relocation->symbol->section_index];
        int64_t value = relocation->type == ARK_RELOC_SECTION16
                            ? (int64_t)owner + 1
                            : (int64_t)output->section_maps[relocation->symbol->section_index].rva - groups[owner].rva +
                                  (int64_t)relocation->symbol->value;
        value += relocation->addend;
        uint64_t offset = (uint64_t)new_offsets[relocation->section_index] + relocation->offset;
        size_t width = relocation->type == ARK_RELOC_SECTION16 ? 2 : 4;
        if (value < 0 || value > (int64_t)(width == 2 ? UINT16_MAX : UINT32_MAX) || offset > file_size ||
            file_size - offset < width) {
            free(new_offsets);
            free(data);
            goto done;
        }
        if (width == 2) {
            put_half(data + offset, (uint16_t)value);
        } else {
            put_word(data + offset, (uint32_t)value);
        }
    }
    for (size_t i = 0; i < count; i++) {
        output->section_maps[i].file_offset = new_offsets[i];
    }
    free(new_offsets);
    free(output->data);
    output->data = data;
    output->size = (size_t)file_size;
    result = ARK_LINK_OK;
done:
    free(sections);
    free(groups);
    free(owners);
    return result;
}
