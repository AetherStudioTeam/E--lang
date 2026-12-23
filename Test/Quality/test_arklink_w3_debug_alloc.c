/* Allocation-failure and offset-overflow checks for PE debug section append. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static size_t allocation_index, failure_index, live_allocations;
static void* tracked_allocations[4096];

static void track_allocation(void* ptr) {
    if (!ptr) {
        return;
    }
    for (size_t i = 0; i < sizeof(tracked_allocations) / sizeof(tracked_allocations[0]); i++) {
        if (!tracked_allocations[i]) {
            tracked_allocations[i] = ptr;
            live_allocations++;
            return;
        }
    }
    assert(0 && "allocation tracker exhausted");
}

static void forget_allocation(void* ptr) {
    if (!ptr) {
        return;
    }
    for (size_t i = 0; i < sizeof(tracked_allocations) / sizeof(tracked_allocations[0]); i++) {
        if (tracked_allocations[i] == ptr) {
            tracked_allocations[i] = NULL;
            live_allocations--;
            return;
        }
    }
}

static void* failing_calloc(size_t count, size_t size) {
    if (++allocation_index == failure_index) {
        return NULL;
    }
    void* ptr = calloc(count, size);
    track_allocation(ptr);
    return ptr;
}

static void* failing_malloc(size_t size) {
    if (++allocation_index == failure_index) {
        return NULL;
    }
    void* ptr = malloc(size);
    track_allocation(ptr);
    return ptr;
}

static void* failing_realloc(void* ptr, size_t size) {
    if (++allocation_index == failure_index) {
        return NULL;
    }
    size_t slot = sizeof(tracked_allocations) / sizeof(tracked_allocations[0]);
    for (size_t i = 0; i < slot; i++) {
        if (ptr && tracked_allocations[i] == ptr) {
            slot = i;
            break;
        }
    }
    void* replacement = realloc(ptr, size);
    if (replacement) {
        if (slot < sizeof(tracked_allocations) / sizeof(tracked_allocations[0])) {
            tracked_allocations[slot] = replacement;
        } else {
            track_allocation(replacement);
        }
    }
    return replacement;
}

static void tracked_free(void* ptr) {
    forget_allocation(ptr);
    free(ptr);
}

#define calloc failing_calloc
#define malloc failing_malloc
#define realloc failing_realloc
#define free tracked_free
#include "../../ArkLink/src/Backend/BackendCommon.c"
#include "../../ArkLink/src/Core/Debug.c"
#undef calloc
#undef malloc
#undef realloc
#undef free

static void build_pe_output(ArkBackendOutput* output, uint32_t old_headers, uint32_t map_offset) {
    size_t size = 0x200;
    uint8_t* data = calloc(1, size);
    assert(data);
    data[0] = 'M';
    data[1] = 'Z';
    uint32_t pe = 0x40;
    memcpy(data + 60, &pe, 4);
    memcpy(data + pe, "PE\0\0", 4);
    uint16_t machine = 0x8664, sections = 1, optional_size = 240;
    memcpy(data + pe + 4, &machine, 2);
    memcpy(data + pe + 6, &sections, 2);
    memcpy(data + pe + 20, &optional_size, 2);
    uint32_t optional = pe + 24;
    uint16_t magic = 0x20b;
    memcpy(data + optional, &magic, 2);
    uint32_t section_align = 0x1000, file_align = 0x200, image_size = 0x2000;
    memcpy(data + optional + 32, &section_align, 4);
    memcpy(data + optional + 36, &file_align, 4);
    memcpy(data + optional + 56, &image_size, 4);
    memcpy(data + optional + 60, &old_headers, 4);
    size_t table = optional + optional_size;
    memcpy(data + table, ".text", 5);
    output->data = data;
    output->size = size;
    output->section_count = 1;
    output->section_maps = calloc(1, sizeof(*output->section_maps));
    assert(output->section_maps);
    output->section_maps[0] = (ArkSectionRvaMap){.rva = 0x1000, .size = 0, .file_offset = map_offset, .flags = 0};
}

static void destroy_writers(Writer* abbrev, Writer* info, Writer* lines) {
    ark_buffer_destroy(abbrev->buffer);
    ark_buffer_destroy(info->buffer);
    ark_buffer_destroy(lines->buffer);
}

static void create_writers(Writer* abbrev, Writer* info, Writer* lines) {
    *abbrev = (Writer){ark_buffer_create(64, 0), 1};
    *info = (Writer){ark_buffer_create(64, 0), 1};
    *lines = (Writer){ark_buffer_create(64, 0), 1};
    assert(abbrev->buffer && info->buffer && lines->buffer);
    uint8_t payload[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    assert(ark_buffer_append(abbrev->buffer, payload, sizeof(payload)) != SIZE_MAX);
    assert(ark_buffer_append(info->buffer, payload, sizeof(payload)) != SIZE_MAX);
    assert(ark_buffer_append(lines->buffer, payload, sizeof(payload)) != SIZE_MAX);
}

static void check_section_map_offset_overflow(void) {
    ArkBackendOutput output = {0};
    build_pe_output(&output, 0x180, UINT32_MAX - 0x7F);
    Writer abbrev, info, lines;
    create_writers(&abbrev, &info, &lines);
    uint8_t* data_before = output.data;
    size_t size_before = output.size;
    ArkSectionRvaMap map_before = output.section_maps[0];
    allocation_index = 0;
    failure_index = 0;
    ArkLinkResult result = append_pe_sections(&output, &abbrev, &info, &lines);
    assert(result == ARK_LINK_ERR_FORMAT);
    assert(output.data == data_before && output.size == size_before);
    assert(memcmp(&output.section_maps[0], &map_before, sizeof(map_before)) == 0);
    destroy_writers(&abbrev, &info, &lines);
    free(output.data);
    free(output.section_maps);
    assert(live_allocations == 0);
}

static size_t run_append_case(size_t fail_at) {
    ArkBackendOutput output = {0};
    build_pe_output(&output, 0x200, 0);
    Writer abbrev, info, lines;
    create_writers(&abbrev, &info, &lines);
    allocation_index = 0;
    failure_index = fail_at;
    uint8_t* data_before = output.data;
    size_t size_before = output.size;
    ArkLinkResult result = append_pe_sections(&output, &abbrev, &info, &lines);
    size_t allocations = allocation_index;
    failure_index = 0;
    if (fail_at == 0) {
        assert(result == ARK_LINK_OK);
        assert(output.data != data_before && output.size > size_before);
    } else {
        assert(result == ARK_LINK_ERR_MEMORY);
        assert(output.data == data_before && output.size == size_before);
    }
    tracked_free(output.data);
    tracked_free(output.section_maps);
    destroy_writers(&abbrev, &info, &lines);
    assert(live_allocations == 0);
    return allocations;
}

int main(void) {
    check_section_map_offset_overflow();
    size_t count = run_append_case(0);
    assert(count > 0);
    for (size_t i = 1; i <= count; i++) {
        run_append_case(i);
    }
    puts("ArkLink W3 debug allocation checks passed");
    return 0;
}
