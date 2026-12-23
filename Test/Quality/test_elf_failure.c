#include <assert.h>
#include <stdlib.h>
#include <stdio.h>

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

/* Older sources selected by ARK_ELF_TEST_SOURCE grow buffers with realloc. */
static inline void* failing_realloc(void* ptr, size_t size) {
    if (++allocation_index == failure_index) {
        return NULL;
    }
    /* Failed realloc preserves the original tracked allocation. */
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
#ifndef ARK_ELF_TEST_SOURCE
#define ARK_ELF_TEST_SOURCE "../../ArkLink/src/Backend/BackendElf.c"
#endif
#include ARK_ELF_TEST_SOURCE
#undef calloc
#undef malloc
#undef realloc
#undef free

static void snapshot(const char* directory, const char* name, const ArkBackendOutput* output) {
    char path[1024];
    assert(snprintf(path, sizeof(path), "%s/%s.elf", directory, name) < (int)sizeof(path));
    FILE* file = fopen(path, "wb");
    assert(file);
    assert(fwrite(output->data, 1, output->size, file) == output->size);
    assert(fclose(file) == 0);
    assert(snprintf(path, sizeof(path), "%s/%s.maps", directory, name) < (int)sizeof(path));
    file = fopen(path, "wb");
    assert(file);
    assert(fwrite(output->section_maps, sizeof(*output->section_maps), output->section_count, file) ==
           output->section_count);
    assert(fclose(file) == 0);
}

static void check_static_segments(const ArkBackendInput* input, const ArkBackendOutput* output) {
    const Elf64_Ehdr* header = (const Elf64_Ehdr*)output->data;
    const Elf64_Phdr* programs = (const Elf64_Phdr*)(output->data + header->e_phoff);
    const Elf64_Phdr* table = &programs[0];
    assert(table->p_type == PT_PHDR && table->p_offset == header->e_phoff);
    assert(table->p_filesz == header->e_phnum * sizeof(*programs));
    assert(table->p_vaddr == output->image_base + table->p_offset);
    assert(programs[1].p_type == PT_LOAD && programs[1].p_offset == 0);
    assert(programs[1].p_vaddr == output->image_base && (programs[1].p_flags & PF_R));
    assert(programs[1].p_filesz >= table->p_offset + table->p_filesz);

    const Elf64_Phdr* tls = NULL;
    uint64_t previous_end = 0;
    for (size_t i = 0; i < header->e_phnum; i++) {
        const Elf64_Phdr* p = &programs[i];
        if (p->p_type == PT_TLS) {
            assert(!tls);
            tls = p;
        }
        if (p->p_type != PT_LOAD) {
            continue;
        }
        assert(p->p_offset + p->p_filesz <= output->size && p->p_memsz >= p->p_filesz);
        assert(p->p_vaddr >= previous_end && p->p_vaddr % p->p_align == p->p_offset % p->p_align);
        assert((p->p_flags & (PF_W | PF_X)) != (PF_W | PF_X));
        previous_end = p->p_vaddr + p->p_memsz;
    }
    for (size_t j = 0; j < input->section_count; j++) {
        const ArkSectionBuffer* s = &input->sections[j];
        if (!s->size) {
            continue;
        }
        const ArkSectionRvaMap* map = &output->section_maps[j];
        uint64_t address = output->image_base + map->rva;
        int covered = 0;
        for (size_t i = 0; i < header->e_phnum; i++) {
            const Elf64_Phdr* p = &programs[i];
            if (p->p_type != PT_LOAD || address < p->p_vaddr || address + s->size > p->p_vaddr + p->p_memsz) {
                continue;
            }
            if (!is_bss_kind(s->kind)) {
                assert(map->file_offset == p->p_offset + address - p->p_vaddr);
                assert(map->file_offset + s->size <= p->p_offset + p->p_filesz);
            }
            assert(p->p_flags & (s->kind == ARK_SECTION_CODE ? PF_X : s->kind == ARK_SECTION_RODATA ? PF_R : PF_W));
            covered++;
        }
        assert(covered == 1);
        if (is_tls_kind(s->kind)) {
            assert(tls && tls->p_align >= s->alignment && tls->p_vaddr <= address);
            assert(address + s->size <= tls->p_vaddr + tls->p_memsz);
            if (s->kind == ARK_SECTION_TDATA) {
                assert(map->file_offset == tls->p_offset + address - tls->p_vaddr);
                assert(map->file_offset + s->size <= tls->p_offset + tls->p_filesz);
            } else {
                assert(address >= tls->p_vaddr + tls->p_filesz);
            }
        }
    }
}

static void check_case(const char* name, ArkBackendInput* input, const char* directory) {
    size_t count = 1;
    for (size_t index = 0; index <= count; index++) {
        allocation_index = 0;
        failure_index = index;
        ArkBackendOutput output = {0};
        ArkLinkResult result = ark_backend_elf_link(NULL, input, &output);
        if (!index) {
            assert(result == ARK_LINK_OK);
            count = directory ? 0 : allocation_index;
            if (directory) {
                snapshot(directory, name, &output);
            }
            assert(output.size > 4 && !memcmp(output.data, "\177ELF", 4));
            assert(output.section_count == input->section_count);
            if (!input->import_count) {
                check_static_segments(input, &output);
            }
        } else {
            assert(result == ARK_LINK_ERR_MEMORY);
            assert(!output.data && !output.section_maps && !output.size && !output.section_count);
        }
        tracked_free(output.data);
        tracked_free(output.section_maps);
        assert(live_allocations == 0);
    }
    printf("ELF %s allocation failures checked: %zu\n", name, count);
}

static void check_full_width_relocation_addresses(void) {
    uint8_t code[16] = {0};
    uint8_t rodata[16] = {0};
    ArkSectionBuffer sections[] = {
        {.data = code, .size = sizeof(code), .kind = ARK_SECTION_CODE, .alignment = 16},
        {.data = rodata, .size = sizeof(rodata), .kind = ARK_SECTION_RODATA, .alignment = 8},
    };
    ArkResolverSymbol symbols[] = {
        {.section_index = 0, .value = 8, .defined = 1},
        {.section_index = 1, .value = 8, .defined = 1},
    };
    ArkResolverReloc relocations[] = {
        {.symbol = &symbols[0], .section_index = 1, .offset = 0, .type = ARK_RELOC_ABS64, .addend = 17},
        {.symbol = &symbols[1], .section_index = 0, .offset = 0, .type = ARK_RELOC_PC32, .addend = -5},
    };
    ArkBackendInput input = {.sections = sections,
                             .section_count = 2,
                             .output_type = ARK_OUTPUT_EXECUTABLE,
                             .image_base = UINT64_C(0x140000000),
                             .relocs = relocations,
                             .reloc_count = 2};
    ArkBackendOutput output = {0};
    failure_index = 0;
    assert(ark_backend_elf_link(NULL, &input, &output) == ARK_LINK_OK);
    uint64_t absolute;
    int32_t relative;
    memcpy(&absolute, output.data + output.section_maps[1].file_offset, 8);
    memcpy(&relative, output.data + output.section_maps[0].file_offset, 4);
    uint64_t code_address = output.image_base + output.section_maps[0].rva;
    uint64_t data_address = output.image_base + output.section_maps[1].rva;
    assert(code_address > UINT32_MAX && data_address > UINT32_MAX);
    assert(absolute == code_address + 8 + 17);
    assert(relative == (int64_t)(data_address + 8 - 5) - (int64_t)(code_address + 4));
    assert(relocations[0].symbol_address_resolved && relocations[0].symbol_address == code_address + 8);
    tracked_free(output.data);
    tracked_free(output.section_maps);
    assert(live_allocations == 0);
}

static void check_object_imports_unsupported(void) {
    uint8_t code[16] = {0xc3};
    ArkSectionBuffer sections[] = {
        {.data = code, .size = sizeof(code), .kind = ARK_SECTION_CODE, .alignment = 16},
    };
    ArkImportEntry imports[] = {{.module = "libc.so.6", .symbol = "puts", .is_function = 1}};
    ArkBackendInput input = {.sections = sections,
                             .section_count = 1,
                             .output_type = ARK_OUTPUT_OBJECT,
                             .imports = imports,
                             .import_count = 1};
    ArkBackendOutput output = {0};
    allocation_index = 0;
    failure_index = 0;
    assert(ark_backend_should_use_dynamic_elf(&input) == 0);
    assert(ark_backend_elf_link(NULL, &input, &output) == ARK_LINK_ERR_UNSUPPORTED);
    assert(!output.data && !output.section_maps && !output.size && !output.section_count);
    assert(live_allocations == 0);
}

int main(int argc, char** argv) {
    check_object_imports_unsupported();
    check_full_width_relocation_addresses();
    const char* directory = argc > 1 ? argv[1] : NULL;
    uint8_t code[32] = {0x31, 0xc0, 0xc3};
    uint8_t data[16] = {1, 2, 3, 4};
    ArkSectionBuffer sections[] = {
        {.data = code, .size = sizeof(code), .kind = ARK_SECTION_CODE, .alignment = 16},
        {.data = data, .size = sizeof(data), .kind = ARK_SECTION_DATA, .alignment = 8},
        {.size = 32, .kind = ARK_SECTION_BSS, .alignment = 16},
        {.data = data, .size = sizeof(data), .kind = ARK_SECTION_RODATA, .alignment = 8},
        {.data = data, .size = sizeof(data), .kind = ARK_SECTION_TDATA, .alignment = 8},
        {.size = 32, .kind = ARK_SECTION_TBSS, .alignment = 16},
    };
    ArkBackendInput input = {.sections = sections, .section_count = 1, .output_type = ARK_OUTPUT_EXECUTABLE};
    check_case("static", &input, directory);
    ArkImportEntry imports[40] = {{.module = "libc.so.6", .symbol = "puts", .is_function = 1}};
    input.imports = imports;
    input.import_count = 1;
    check_case("dynamic", &input, directory);

    imports[1] = (ArkImportEntry){.module = "libc.so.6", .symbol = "environ"};
    ArkResolverSymbol imported_symbols[] = {
        {.name = "puts", .import_module = "libc.so.6"},
        {.name = "environ", .import_module = "libc.so.6"},
    };
    ArkResolverReloc imported_relocations[] = {
        {.symbol = &imported_symbols[0], .section_index = 0, .offset = 8, .type = 1},
        {.symbol = &imported_symbols[1], .section_index = 0, .offset = 16, .type = 1},
    };
    input.import_count = 2;
    input.relocs = imported_relocations;
    input.reloc_count = 2;
    check_case("dynamic_relocations", &input, directory);
    input.relocs = NULL;
    input.reloc_count = 0;

    char names[40][32];
    ArkExportEntry exports[40] = {0};
    for (size_t i = 0; i < 40; i++) {
        snprintf(names[i], sizeof(names[i]), "symbol_%zu", i);
        exports[i].name = names[i];
        exports[i].section_index = 0;
        exports[i].is_function = 1;
        imports[i].module = "libc.so.6";
        imports[i].symbol = names[i];
        imports[i].is_function = (int)(i % 2);
    }
    input.import_count = 0;
    input.exports = exports;
    input.export_count = 40;
    check_case("export_growth", &input, directory);
    input.export_count = 0;
    input.import_count = 40;
    check_case("import_growth", &input, directory);

    input.import_count = 0;
    input.section_count = 4;
    ArkResolverSymbol symbol = {.name = "data_symbol", .section_index = 1, .value = 8};
    ArkResolverReloc relocation = {.symbol = &symbol, .section_index = 0, .offset = 8, .type = 1};
    input.relocs = &relocation;
    input.reloc_count = 1;
    check_case("sections_relocation", &input, directory);
    input.section_count = 6;
    check_case("tls", &input, directory);
    ArkSectionBuffer swap = sections[4];
    sections[4] = sections[5];
    sections[5] = swap;
    check_case("tls_reordered", &input, directory);
    input.section_count = 5;
    check_case("tls_uninitialized", &input, directory);
    input.section_count = 4;
    sections[0].alignment = 8192;
    check_case("aligned_code", &input, directory);
    return 0;
}
