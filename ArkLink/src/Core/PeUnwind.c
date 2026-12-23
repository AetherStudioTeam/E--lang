#include "ArkLink/Debug.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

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
static int row_compare(const void* a, const void* b) {
    uint32_t x = word(a), y = word(b);
    return x < y ? -1 : x > y ? 1 : 0;
}

/* COFF RUNTIME_FUNCTION rows already contain relocated RVAs. Consolidate and
 * sort them into one exception directory, independent of input object order. */
ArkLinkResult ark_pe_append_unwind(ArkLinkUnit* const* units, size_t count, ArkBackendOutput* output) {
    if (!output || (count > 0 && !units) || (output->section_count > 0 && !output->section_maps) ||
        (output->size > 0 && !output->data)) {
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }
    ArkBuffer* rows = ark_buffer_create(128, 0);
    if (!rows) {
        return ARK_LINK_ERR_MEMORY;
    }
    size_t base = 0;
    for (size_t i = 0; i < count; i++) {
        if (!units[i]) {
            continue;
        }
        if (units[i]->section_count && !units[i]->sections) {
            ark_buffer_destroy(rows);
            return ARK_LINK_ERR_FORMAT;
        }
        for (size_t j = 0; j < units[i]->section_count; j++) {
            const ArkLinkSection* source = &units[i]->sections[j];
            if (strcmp(source->name, ".pdata") && strncmp(source->name, ".pdata$", 7)) {
                continue;
            }
            if (source->size % 12 || base + j >= output->section_count) {
                ark_buffer_destroy(rows);
                return ARK_LINK_ERR_FORMAT;
            }
            const ArkSectionRvaMap* map = &output->section_maps[base + j];
            if (!bounded(map->file_offset, source->size, output->size)) {
                ark_buffer_destroy(rows);
                return ARK_LINK_ERR_FORMAT;
            }
            if (ark_buffer_append(rows, output->data + map->file_offset, source->size) == SIZE_MAX) {
                ark_buffer_destroy(rows);
                return ARK_LINK_ERR_MEMORY;
            }
        }
        base += units[i]->section_count;
    }
    if (!rows->size) {
        ark_buffer_destroy(rows);
        return ARK_LINK_OK;
    }
    if (rows->size > UINT32_MAX || output->size < 64 || memcmp(output->data, "MZ", 2)) {
        ark_buffer_destroy(rows);
        return ARK_LINK_ERR_FORMAT;
    }
    size_t signature = word(output->data + 60);
    if (!bounded(signature, 24, output->size) || memcmp(output->data + signature, "PE\0\0", 4)) {
        ark_buffer_destroy(rows);
        return ARK_LINK_ERR_FORMAT;
    }
    size_t optional = signature + 24, table = optional + half(output->data + signature + 20);
    uint16_t sections = half(output->data + signature + 6);
    if (sections >= 96 || !bounded(optional, 240, output->size) || half(output->data + optional) != 0x20b ||
        !bounded(table, (size_t)sections * 40, output->size) || word(output->data + signature + 12)) {
        ark_buffer_destroy(rows);
        return ARK_LINK_ERR_FORMAT;
    }
    uint32_t section_align = word(output->data + optional + 32), file_align = word(output->data + optional + 36);
    uint32_t old_headers = word(output->data + optional + 60), old_image = word(output->data + optional + 56);
    if (!section_align || (section_align & (section_align - 1)) || !file_align || (file_align & (file_align - 1)) ||
        old_headers > output->size || table + (size_t)sections * 40 > old_headers) {
        ark_buffer_destroy(rows);
        return ARK_LINK_ERR_FORMAT;
    }
    qsort(rows->data, rows->size / 12, 12, row_compare);
    uint32_t previous_end = 0;
    for (size_t i = 0; i < rows->size; i += 12) {
        uint32_t begin = word(rows->data + i), end = word(rows->data + i + 4), unwind = word(rows->data + i + 8);
        if (begin < previous_end || begin >= end || end > old_image || unwind >= old_image || (unwind & 3)) {
            ark_buffer_destroy(rows);
            return ARK_LINK_ERR_FORMAT;
        }
        previous_end = end;
    }
    uint64_t headers = ((uint64_t)table + ((uint64_t)sections + 1) * 40 + file_align - 1) & ~(uint64_t)(file_align - 1);
    if (headers < old_headers) {
        headers = old_headers;
    }
    uint64_t extra = headers - old_headers;
    uint64_t raw = ((uint64_t)output->size + extra + file_align - 1) & ~(uint64_t)(file_align - 1);
    uint64_t raw_size = ((uint64_t)rows->size + file_align - 1) & ~(uint64_t)(file_align - 1);
    uint64_t rva = ((uint64_t)old_image + section_align - 1) & ~(uint64_t)(section_align - 1);
    uint64_t image = (rva + rows->size + section_align - 1) & ~(uint64_t)(section_align - 1);
    if (raw + raw_size > UINT32_MAX || image > UINT32_MAX || headers > UINT32_MAX) {
        ark_buffer_destroy(rows);
        return ARK_LINK_ERR_FORMAT;
    }
    uint8_t* data = calloc(1, (size_t)(raw + raw_size));
    if (!data) {
        ark_buffer_destroy(rows);
        return ARK_LINK_ERR_MEMORY;
    }
    memcpy(data, output->data, old_headers);
    memcpy(data + headers, output->data + old_headers, output->size - old_headers);
    for (size_t i = 0; i < sections; i++) {
        uint8_t* header = data + table + i * 40;
        for (size_t field = 20; field <= 28; field += 4) {
            uint32_t offset = word(header + field);
            if (offset) {
                put_word(header + field, offset + (uint32_t)extra);
            }
        }
    }
    uint8_t* header = data + table + (size_t)sections * 40;
    memset(header, 0, 40);
    memcpy(header, ".pdata", 6);
    put_word(header + 8, (uint32_t)rows->size);
    put_word(header + 12, (uint32_t)rva);
    put_word(header + 16, (uint32_t)raw_size);
    put_word(header + 20, (uint32_t)raw);
    put_word(header + 36, 0x40000040);
    memcpy(data + raw, rows->data, rows->size);
    put_half(data + signature + 6, sections + 1);
    put_word(data + optional + 56, (uint32_t)image);
    put_word(data + optional + 60, (uint32_t)headers);
    put_word(data + optional + 8, word(data + optional + 8) + (uint32_t)raw_size);
    put_word(data + optional + 112 + 3 * 8, (uint32_t)rva);
    put_word(data + optional + 112 + 3 * 8 + 4, (uint32_t)rows->size);
    for (size_t i = 0; i < output->section_count; i++) {
        if (output->section_maps[i].file_offset) {
            output->section_maps[i].file_offset += (uint32_t)extra;
        }
    }
    free(output->data);
    output->data = data;
    output->size = (size_t)(raw + raw_size);
    ark_buffer_destroy(rows);
    return ARK_LINK_OK;
}
