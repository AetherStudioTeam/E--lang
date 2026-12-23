/* Regression checks for ArkLink W3 low bug/memory/error-handling fixes. */
#include "ArkLink/Arklink.h"
#include "ArkLink/Backend.h"
#include "ArkLink/Debug.h"
#include "ArkLink/ElfFormat.h"
#include "ArkLink/Loader.h"
#include "ArkLink/Resolver.h"
#include "ArkLink/SessionInternal.h"
#include "ArkLink/StaticGot.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void put_u16(uint8_t* p, uint16_t v) {
    memcpy(p, &v, sizeof(v));
}

static void put_u32(uint8_t* p, uint32_t v) {
    memcpy(p, &v, sizeof(v));
}

static void write_file(const char* path, const uint8_t* data, size_t size) {
    FILE* file = fopen(path, "wb");
    assert(file);
    assert(fwrite(data, 1, size, file) == size);
    assert(fclose(file) == 0);
}

static uint32_t pe_optional_offset(const uint8_t* data) {
    uint32_t pe_offset = 0;
    memcpy(&pe_offset, data + 60, sizeof(pe_offset));
    return pe_offset + 24;
}

static uint32_t pe_base_of_code(const uint8_t* data) {
    uint32_t base = 0;
    memcpy(&base, data + pe_optional_offset(data) + 20, sizeof(base));
    return base;
}

static void check_dynamic_elf_phdr_and_bss(void) {
    uint8_t code[16] = {0};
    uint8_t data[16] = {0};
    ArkSectionBuffer sections[] = {
        {.data = code, .size = sizeof(code), .kind = ARK_SECTION_CODE, .alignment = 16},
        {.data = data, .size = sizeof(data), .kind = ARK_SECTION_DATA, .alignment = 8},
        {.size = 32, .kind = ARK_SECTION_BSS, .alignment = 16},
        {.size = 64, .kind = ARK_SECTION_BSS, .alignment = 32},
    };
    ArkBackendInput input = {.sections = sections,
                             .section_count = 4,
                             .entry_section = 0,
                             .output_type = ARK_OUTPUT_EXECUTABLE,
                             .image_base = 0x400000};
    ArkBackendOutput output = {0};
    assert(ark_backend_elf_dynamic_link(NULL, &input, &output) == ARK_LINK_OK);
    const Elf64_Ehdr* header = (const Elf64_Ehdr*)output.data;
    assert(header->e_phoff == sizeof(Elf64_Ehdr));
    assert(header->e_phnum == 8);
    const Elf64_Phdr* programs = (const Elf64_Phdr*)(output.data + header->e_phoff);
    assert(programs[0].p_type == 6 && programs[0].p_flags == PF_R);
    assert(programs[0].p_offset == sizeof(Elf64_Ehdr));
    assert(programs[0].p_vaddr == output.image_base + programs[0].p_offset);
    assert(programs[0].p_filesz == header->e_phnum * sizeof(Elf64_Phdr));
    assert(programs[0].p_memsz == programs[0].p_filesz && programs[0].p_align == 8);
    assert(programs[1].p_type == PT_LOAD && programs[1].p_offset == 0);
    assert(programs[1].p_filesz >= programs[0].p_offset + programs[0].p_filesz);
    const Elf64_Shdr* shdrs = (const Elf64_Shdr*)(output.data + header->e_shoff);
    for (size_t i = 2; i < 4; i++) {
        assert(output.section_maps[i].file_offset <= output.size);
        assert(shdrs[1 + i].sh_type == SHT_NOBITS);
        assert(shdrs[1 + i].sh_offset == shdrs[header->e_shstrndx].sh_offset);
        assert(shdrs[1 + i].sh_addr - output.image_base == output.section_maps[i].rva);
    }
    assert(shdrs[4].sh_addr > shdrs[3].sh_addr);
    free(output.data);
    free(output.section_maps);

    ArkBackendOutput shared = {0};
    input.output_type = ARK_OUTPUT_SHARED_LIB;
    input.image_base = 0;
    assert(ark_backend_elf_dynamic_link(NULL, &input, &shared) == ARK_LINK_OK);
    header = (const Elf64_Ehdr*)shared.data;
    assert(header->e_phnum == 7);
    programs = (const Elf64_Phdr*)(shared.data + header->e_phoff);
    assert(programs[0].p_type == 6 && programs[0].p_vaddr == sizeof(Elf64_Ehdr));
    assert(programs[0].p_filesz == header->e_phnum * sizeof(Elf64_Phdr));
    free(shared.data);
    free(shared.section_maps);
}

static void check_dynamic_error_status(void) {
    uint8_t code[16] = {0};
    ArkSectionBuffer bad_align = {.data = code, .size = sizeof(code), .kind = ARK_SECTION_CODE, .alignment = 3};
    ArkBackendInput input = {.sections = &bad_align, .section_count = 1, .output_type = ARK_OUTPUT_SHARED_LIB};
    ArkBackendOutput output = {0};
    assert(ark_backend_elf_dynamic_link(NULL, &input, &output) == ARK_LINK_ERR_FORMAT);
    assert(!output.data && !output.section_maps);
    ArkSectionBuffer huge = {.data = code, .size = UINT32_MAX, .kind = ARK_SECTION_CODE, .alignment = 16};
    input.sections = &huge;
    assert(ark_backend_elf_dynamic_link(NULL, &input, &output) == ARK_LINK_ERR_FORMAT);
    assert(!output.data && !output.section_maps);
}

static void check_pe_base_of_code(void) {
    char dummy = 0;
    uint8_t code[16] = {0};
    ArkSectionBuffer code_sec = {.data = code,
                                 .size = sizeof(code),
                                 .kind = ARK_SECTION_CODE,
                                 .flags = ARK_SECTION_READ | ARK_SECTION_EXEC,
                                 .alignment = 0x2000};
    ArkBackendInput input = {.sections = &code_sec,
                             .section_count = 1,
                             .entry_section = 0,
                             .output_type = ARK_OUTPUT_EXECUTABLE,
                             .image_base = 0x140000000};
    ArkBackendOutput output = {0};
    assert(ark_backend_pe_link((ArkLinkContext*)&dummy, &input, &output) == ARK_LINK_OK);
    assert(output.section_maps[0].rva == 0x2000);
    assert(pe_base_of_code(output.data) == output.section_maps[0].rva);
    free(output.data);
    free(output.section_maps);

    ArkSectionBuffer data_sec = {.data = code,
                                 .size = sizeof(code),
                                 .kind = ARK_SECTION_DATA,
                                 .flags = ARK_SECTION_READ | ARK_SECTION_WRITE,
                                 .alignment = 16};
    input.sections = &data_sec;
    input.entry_section = 0;
    output = (ArkBackendOutput){0};
    assert(ark_backend_pe_link((ArkLinkContext*)&dummy, &input, &output) == ARK_LINK_OK);
    assert(pe_base_of_code(output.data) == 0);
    free(output.data);
    free(output.section_maps);

    code_sec.alignment = 16;
    input.sections = &code_sec;
    output = (ArkBackendOutput){0};
    assert(ark_backend_pe_link((ArkLinkContext*)&dummy, &input, &output) == ARK_LINK_OK);
    assert(pe_base_of_code(output.data) == 0x1000);
    free(output.data);
    free(output.section_maps);
}

static void check_pe_coalesce_no_partial_mutation(void) {
    char dummy = 0;
    uint8_t code[32] = {0};
    ArkSectionBuffer sec = {.data = code,
                            .size = sizeof(code),
                            .kind = ARK_SECTION_CODE,
                            .flags = ARK_SECTION_READ | ARK_SECTION_EXEC,
                            .alignment = 16};
    ArkBackendInput input = {.sections = &sec,
                             .section_count = 1,
                             .entry_section = 0,
                             .output_type = ARK_OUTPUT_EXECUTABLE,
                             .image_base = 0x140000000};
    ArkBackendOutput output = {0};
    assert(ark_backend_pe_link((ArkLinkContext*)&dummy, &input, &output) == ARK_LINK_OK);
    ArkSectionRvaMap before = output.section_maps[0];
    uint8_t* data_before = output.data;
    size_t size_before = output.size;

    ArkResolverSymbol symbol = {.section_index = 0, .defined = 1};
    ArkResolverReloc bad_section = {.symbol = &symbol, .section_index = 99, .offset = 0, .type = ARK_RELOC_SECTION16};
    input.relocs = &bad_section;
    input.reloc_count = 1;
    assert(ark_pe_coalesce_sections(&input, &output) == ARK_LINK_ERR_FORMAT);
    assert(output.data == data_before && output.size == size_before);
    assert(memcmp(&output.section_maps[0], &before, sizeof(before)) == 0);

    ArkResolverSymbol bad_symbol = {.section_index = 99, .defined = 1};
    ArkResolverReloc bad_symbol_reloc = {
        .symbol = &bad_symbol, .section_index = 0, .offset = 0, .type = ARK_RELOC_SECTION16};
    input.relocs = &bad_symbol_reloc;
    assert(ark_pe_coalesce_sections(&input, &output) == ARK_LINK_ERR_FORMAT);
    assert(output.data == data_before && output.size == size_before);
    assert(memcmp(&output.section_maps[0], &before, sizeof(before)) == 0);

    ArkResolverReloc bad_offset = {
        .symbol = &symbol, .section_index = 0, .offset = 0xFFFFFFF0u, .type = ARK_RELOC_SECTION16};
    input.relocs = &bad_offset;
    assert(ark_pe_coalesce_sections(&input, &output) == ARK_LINK_ERR_FORMAT);
    assert(output.data == data_before && output.size == size_before);
    assert(memcmp(&output.section_maps[0], &before, sizeof(before)) == 0);

    input.relocs = NULL;
    input.reloc_count = 0;
    assert(ark_pe_coalesce_sections(&input, &output) == ARK_LINK_OK);
    assert(output.data != data_before && output.size > 0);
    assert(output.section_maps[0].file_offset <= output.size);
    free(output.data);
    free(output.section_maps);
}

static void check_pe_export_ordinal_limit(void) {
    char dummy = 0;
    uint8_t code[16] = {0};
    ArkSectionBuffer sec = {.data = code,
                            .size = sizeof(code),
                            .kind = ARK_SECTION_CODE,
                            .flags = ARK_SECTION_READ | ARK_SECTION_EXEC,
                            .alignment = 16};
    ArkExportEntry* exports = calloc((size_t)UINT16_MAX + 2, sizeof(*exports));
    assert(exports);
    ArkBackendInput input = {.sections = &sec,
                             .section_count = 1,
                             .entry_section = 0,
                             .exports = exports,
                             .export_count = (size_t)UINT16_MAX + 2,
                             .output_type = ARK_OUTPUT_EXECUTABLE,
                             .image_base = 0x140000000};
    ArkBackendOutput output = {0};
    assert(ark_backend_pe_link((ArkLinkContext*)&dummy, &input, &output) == ARK_LINK_ERR_FORMAT);
    assert(!output.data && !output.section_maps && !output.size && !output.section_count);
    free(exports);
}

static void check_pe_null_import_validation(void) {
    char dummy = 0;
    uint8_t code[16] = {0};
    ArkSectionBuffer sec = {.data = code,
                            .size = sizeof(code),
                            .kind = ARK_SECTION_CODE,
                            .flags = ARK_SECTION_READ | ARK_SECTION_EXEC,
                            .alignment = 16};
    ArkImportEntry imports[2] = {{.module = NULL, .symbol = "f", .is_function = 1},
                                 {.module = "m.dll", .symbol = NULL, .is_function = 1}};
    ArkBackendInput input = {.sections = &sec,
                             .section_count = 1,
                             .entry_section = 0,
                             .imports = imports,
                             .import_count = 1,
                             .output_type = ARK_OUTPUT_EXECUTABLE,
                             .image_base = 0x140000000};
    ArkBackendOutput output = {0};
    assert(ark_backend_pe_link((ArkLinkContext*)&dummy, &input, &output) == ARK_LINK_ERR_INVALID_ARGUMENT);
    assert(!output.data && !output.section_maps);
    input.imports = &imports[1];
    assert(ark_backend_pe_link((ArkLinkContext*)&dummy, &input, &output) == ARK_LINK_ERR_INVALID_ARGUMENT);
    assert(!output.data && !output.section_maps);
}

static void check_pe_section_names(void) {
    char dummy = 0;
    enum { COUNT = 10001 };
    ArkSectionBuffer* sections = calloc(COUNT, sizeof(*sections));
    assert(sections);
    uint8_t byte = 0xc3;
    for (size_t i = 0; i < COUNT; i++) {
        sections[i].kind = ARK_SECTION_UNKNOWN;
        sections[i].flags = ARK_SECTION_READ | ARK_SECTION_WRITE;
        sections[i].alignment = 16;
    }
    sections[COUNT - 1].data = &byte;
    sections[COUNT - 1].size = 1;
    ArkBackendInput input = {.sections = sections,
                             .section_count = COUNT,
                             .entry_section = 0,
                             .output_type = ARK_OUTPUT_EXECUTABLE,
                             .image_base = 0x140000000};
    ArkBackendOutput output = {0};
    assert(ark_backend_pe_link((ArkLinkContext*)&dummy, &input, &output) == ARK_LINK_OK);
    uint32_t optional = pe_optional_offset(output.data);
    uint16_t optional_size = 0;
    memcpy(&optional_size, output.data + optional - 4, sizeof(optional_size));
    size_t table = (size_t)optional + optional_size;
    char name0[9] = {0};
    char name1000[9] = {0};
    char name10000[9] = {0};
    memcpy(name0, output.data + table, 8);
    memcpy(name1000, output.data + table + 1000 * 40, 8);
    memcpy(name10000, output.data + table + 10000 * 40, 8);
    assert(strcmp(name0, "s0") == 0);
    assert(strcmp(name1000, "s1000") == 0);
    assert(strcmp(name10000, "s10000") == 0);
    free(output.data);
    free(output.section_maps);
    free(sections);
}

static void check_pe_unwind_validation(void) {
    ArkBackendOutput output = {0};
    ArkLinkUnit* unit = ark_link_unit_create("unwind");
    assert(unit);
    ArkLinkUnit* units[] = {unit};
    assert(ark_pe_append_unwind(NULL, 1, &output) == ARK_LINK_ERR_INVALID_ARGUMENT);
    assert(ark_pe_append_unwind(units, 1, NULL) == ARK_LINK_ERR_INVALID_ARGUMENT);
    output.section_count = 1;
    assert(ark_pe_append_unwind(units, 1, &output) == ARK_LINK_ERR_INVALID_ARGUMENT);
    output.section_count = 0;
    output.size = 1;
    assert(ark_pe_append_unwind(units, 1, &output) == ARK_LINK_ERR_INVALID_ARGUMENT);
    output = (ArkBackendOutput){0};
    unit->section_count = 1;
    assert(ark_pe_append_unwind(units, 1, &output) == ARK_LINK_ERR_FORMAT);
    unit->section_count = 0;
    assert(ark_pe_append_unwind(units, 1, &output) == ARK_LINK_OK);
    ark_link_unit_destroy(unit);
}

static void check_reloc_process_all_validation(void) {
    uint8_t data[8] = {0};
    ArkResolverReloc relocs[1] = {{0}};
    assert(ark_reloc_process_all(NULL, 0, NULL, NULL, NULL, NULL, 0, NULL) == 0);
    assert(ark_reloc_process_all(NULL, 1, ark_reloc_apply_elf, NULL, NULL, data, sizeof(data), NULL) == -1);
    assert(ark_reloc_process_all(relocs, 1, NULL, NULL, NULL, data, sizeof(data), NULL) == -1);
    assert(ark_reloc_process_all(relocs, 1, ark_reloc_apply_elf, NULL, NULL, NULL, 0, NULL) == -1);
}

static void check_session_errors_and_overflow(void) {
    ArkLinkSession* session = arklink_session_create();
    assert(session);
    assert(arklink_session_set_output(session, NULL) == ARK_LINK_ERR_INVALID_ARGUMENT);
    assert(strcmp(arklink_session_get_error(session), "Unknown error") != 0);
    assert(arklink_session_set_entry_point(session, NULL) == ARK_LINK_ERR_INVALID_ARGUMENT);
    assert(arklink_session_add_input(session, NULL) == ARK_LINK_ERR_INVALID_ARGUMENT);
    assert(arklink_session_add_import(session, NULL, "f", 1) == ARK_LINK_ERR_INVALID_ARGUMENT);
    assert(arklink_session_set_output_kind(session, (ArkLinkOutputKind)99) == ARK_LINK_ERR_INVALID_ARGUMENT);
    assert(arklink_session_set_subsystem(session, (ArkSubsystem)99) == ARK_LINK_ERR_INVALID_ARGUMENT);
    assert(arklink_session_set_stack_size(session, 0) == ARK_LINK_ERR_INVALID_ARGUMENT);
    assert(strstr(arklink_session_get_error(session), "Invalid") != NULL);
    assert(arklink_session_add_import(session, "m.dll", "f", 1) == ARK_LINK_OK);
    assert(arklink_session_add_import(session, "m.dll", "f", 1) == ARK_LINK_OK);
    assert(arklink_session_add_import(session, "m.dll", "f", 0) == ARK_LINK_ERR_INVALID_ARGUMENT);
    assert(strstr(arklink_session_get_error(session), "Conflicting import") != NULL);
    assert(arklink_session_add_import(session, "other.dll", "f", 1) == ARK_LINK_ERR_INVALID_ARGUMENT);
    session->input_count = SIZE_MAX / sizeof(char*);
    assert(arklink_session_add_input(session, "input.kro") == ARK_LINK_ERR_MEMORY);
    assert(strstr(arklink_session_get_error(session), "Too many input files") != NULL);
    session->input_count = 0;
    arklink_session_destroy(session);
}

static void check_static_got_validation(void) {
    uint8_t code[16] = {0};
    ArkSectionBuffer section = {.data = code, .size = sizeof(code), .kind = ARK_SECTION_CODE, .alignment = 16};
    ArkBackendInput input = {.sections = &section, .section_count = 1, .output_type = ARK_OUTPUT_EXECUTABLE};
    ArkResolverSymbol symbol = {.name = "s", .defined = 1, .section_index = 0, .value = 0};
    ArkResolverReloc reloc = {.symbol = NULL, .section_index = 0, .offset = 0, .type = ARK_RELOC_GOTPC32};
    ArkResolverPlan plan = {
        .backend_input = &input, .symbols = &symbol, .symbol_count = 1, .relocs = &reloc, .reloc_count = 1};
    assert(ark_resolver_static_got(&plan) == ARK_LINK_ERR_FORMAT);
    reloc.symbol = &symbol;
    plan.symbols = NULL;
    plan.symbol_count = 0;
    assert(ark_resolver_static_got(&plan) == ARK_LINK_ERR_FORMAT);
    plan.symbols = &symbol;
    plan.symbol_count = 1;
    symbol.defined = 0;
    assert(ark_resolver_static_got(&plan) == ARK_LINK_ERR_FORMAT);
    symbol.defined = 1;
    reloc.section_index = 5;
    assert(ark_resolver_static_got(&plan) == ARK_LINK_ERR_FORMAT);
    reloc.section_index = 0;
    plan.relocs = NULL;
    assert(ark_resolver_static_got(&plan) == ARK_LINK_ERR_INVALID_ARGUMENT);
    plan.relocs = &reloc;

    ArkResolverSymbol* symbols = calloc(1, sizeof(*symbols));
    ArkResolverReloc* relocs = calloc(1, sizeof(*relocs));
    ArkSectionBuffer* sections = calloc(1, sizeof(*sections));
    assert(symbols && relocs && sections);
    symbols[0] = (ArkResolverSymbol){.name = "s", .defined = 1, .section_index = 0, .value = 0};
    relocs[0] = (ArkResolverReloc){.symbol = &symbols[0], .section_index = 0, .offset = 0, .type = ARK_RELOC_GOTPC32};
    sections[0] = (ArkSectionBuffer){.data = code, .size = sizeof(code), .kind = ARK_SECTION_CODE, .alignment = 16};
    input.sections = sections;
    input.section_count = 1;
    plan = (ArkResolverPlan){
        .backend_input = &input, .symbols = symbols, .symbol_count = 1, .relocs = relocs, .reloc_count = 1};
    assert(ark_resolver_static_got(&plan) == ARK_LINK_OK);
    assert(plan.symbol_count == 2 && plan.reloc_count == 2 && input.section_count == 2);
    for (size_t i = 0; i < plan.symbol_count; i++) {
        if (plan.symbols[i].name_owned) {
            free((void*)plan.symbols[i].name);
        }
    }
    free(plan.symbols);
    free(plan.relocs);
    free(input.sections);
}

static void build_elf_header(uint8_t* image, uint64_t shoff, uint16_t shnum, uint16_t shstrndx) {
    memset(image, 0, sizeof(Elf64_Ehdr));
    Elf64_Ehdr header = {0};
    memcpy(header.e_ident, ELFMAG, SELFMAG);
    header.e_ident[EI_CLASS] = ELFCLASS64;
    header.e_ident[EI_DATA] = ELFDATA2LSB;
    header.e_ident[EI_VERSION] = EV_CURRENT;
    header.e_type = 1;
    header.e_machine = EM_X86_64;
    header.e_version = EV_CURRENT;
    header.e_shoff = shoff;
    header.e_ehsize = sizeof(Elf64_Ehdr);
    header.e_shentsize = sizeof(Elf64_Shdr);
    header.e_shnum = shnum;
    header.e_shstrndx = shstrndx;
    memcpy(image, &header, sizeof(header));
}

static void check_loader_elf_context_and_out_unit(const char* directory) {
    char path[1024];
    uint8_t image[sizeof(Elf64_Ehdr)] = {0};
    build_elf_header(image, 0x1000, 1, 0);
    assert(snprintf(path, sizeof(path), "%s/bad-shoff.elf", directory) < (int)sizeof(path));
    write_file(path, image, sizeof(image));
    ArkLinkUnit* unit = (ArkLinkUnit*)&image;
    assert(ark_link_load_elf(path, &unit) == ARK_LINK_ERR_FORMAT);
    assert(unit == NULL);

    build_elf_header(image, sizeof(Elf64_Ehdr), 0, 0);
    assert(snprintf(path, sizeof(path), "%s/extended-shnum.elf", directory) < (int)sizeof(path));
    write_file(path, image, sizeof(image));
    unit = (ArkLinkUnit*)&image;
    assert(ark_link_load_elf(path, &unit) == ARK_LINK_ERR_UNSUPPORTED);
    assert(unit == NULL);

    build_elf_header(image, sizeof(Elf64_Ehdr), 1, 0xffff);
    assert(snprintf(path, sizeof(path), "%s/xindex.elf", directory) < (int)sizeof(path));
    write_file(path, image, sizeof(image));
    unit = (ArkLinkUnit*)&image;
    assert(ark_link_load_elf(path, &unit) == ARK_LINK_ERR_UNSUPPORTED);
    assert(unit == NULL);

    assert(snprintf(path, sizeof(path), "%s/missing.kro", directory) < (int)sizeof(path));
    unit = (ArkLinkUnit*)&image;
    assert(ark_loader_load_unit(NULL, path, NULL, &unit, NULL) == ARK_LINK_ERR_NOT_FOUND);
    assert(unit == NULL);
    assert(snprintf(path, sizeof(path), "%s/unknown.txt", directory) < (int)sizeof(path));
    unit = (ArkLinkUnit*)&image;
    assert(ark_loader_load_unit(NULL, path, NULL, &unit, NULL) == ARK_LINK_ERR_UNSUPPORTED);
    assert(unit == NULL);
}

static void build_kro(const char* path, uint32_t text_size, uint32_t text_reloc_count, uint32_t sym_count,
                      uint32_t strtab_size, uint32_t bss_size, uint32_t bss_align, int with_symbol, int with_reloc) {
    const size_t header_size = 68;
    const size_t sym_bytes = (size_t)sym_count * 32;
    const size_t reloc_bytes = (size_t)text_reloc_count * 16;
    const size_t total = header_size + text_size + sym_bytes + reloc_bytes + strtab_size;
    uint8_t* image = calloc(1, total);
    assert(image);
    put_u32(image + 0, 0x004F524B);
    put_u32(image + 4, 2);
    put_u32(image + 16, text_size);
    put_u32(image + 28, bss_size);
    put_u32(image + 32, text_reloc_count);
    put_u32(image + 48, bss_align);
    put_u32(image + 52, sym_count);
    put_u32(image + 56, strtab_size);
    put_u32(image + 60, text_reloc_count);
    put_u32(image + 64, 0x8664u);
    size_t pos = header_size;
    if (text_size) {
        image[pos] = 0xc3;
        pos += text_size;
    }
    if (sym_count && with_symbol) {
        put_u32(image + pos + 0, 0);
        put_u32(image + pos + 12, 0);
        put_u32(image + pos + 16, 1);
        put_u32(image + pos + 20, 1);
    }
    pos += sym_bytes;
    if (text_reloc_count && with_reloc) {
        put_u32(image + pos + 0, 0);
        put_u32(image + pos + 4, 0);
        put_u32(image + pos + 8, 1);
        put_u32(image + pos + 12, 0);
    }
    pos += reloc_bytes;
    if (strtab_size >= 2) {
        image[pos] = 'a';
        image[pos + 1] = 0;
    }
    write_file(path, image, total);
    free(image);
}

static void check_loader_kro_validation(const char* directory) {
    char path[1024];
    ArkLinkUnit* unit = (ArkLinkUnit*)&path;
    assert(snprintf(path, sizeof(path), "%s/bad-align.kro", directory) < (int)sizeof(path));
    build_kro(path, 0, 0, 0, 0, 16, 3, 0, 0);
    unit = (ArkLinkUnit*)&path;
    assert(ark_link_load_kro(path, &unit) == ARK_LINK_ERR_FORMAT);
    assert(unit == NULL);

    assert(snprintf(path, sizeof(path), "%s/zero-align.kro", directory) < (int)sizeof(path));
    build_kro(path, 0, 0, 0, 0, 16, 0, 0, 0);
    unit = NULL;
    assert(ark_link_load_kro(path, &unit) == ARK_LINK_OK);
    assert(unit && unit->section_count == 1 && unit->sections[0].kind == ARK_SECTION_BSS);
    assert(unit->sections[0].alignment == 16);
    ark_link_unit_destroy(unit);

    assert(snprintf(path, sizeof(path), "%s/absent-reloc.kro", directory) < (int)sizeof(path));
    build_kro(path, 0, 1, 1, 2, 0, 8, 1, 1);
    unit = (ArkLinkUnit*)&path;
    assert(ark_link_load_kro(path, &unit) == ARK_LINK_ERR_FORMAT);
    assert(unit == NULL);

    assert(snprintf(path, sizeof(path), "%s/no-symbols-reloc.kro", directory) < (int)sizeof(path));
    build_kro(path, 4, 1, 0, 0, 0, 8, 0, 1);
    unit = (ArkLinkUnit*)&path;
    assert(ark_link_load_kro(path, &unit) == ARK_LINK_ERR_FORMAT);
    assert(unit == NULL);

    assert(snprintf(path, sizeof(path), "%s/valid.kro", directory) < (int)sizeof(path));
    build_kro(path, 4, 0, 1, 2, 0, 8, 1, 0);
    unit = NULL;
    assert(ark_link_load_kro(path, &unit) == ARK_LINK_OK);
    assert(unit && unit->symbol_count == 1 && unit->symbols[0].name);
    assert(strcmp(unit->symbols[0].name, "a") == 0);
    ark_link_unit_destroy(unit);
}

static void build_coff_sections(const char* path, int include_debug, int include_pdata) {
    uint32_t count = 1 + (include_debug ? 1 : 0) + (include_pdata ? 1 : 0);
    size_t headers = 20 + (size_t)count * 40;
    size_t total = headers + 4 * count;
    uint8_t* image = calloc(1, total);
    assert(image);
    put_u16(image + 0, 0x8664);
    put_u16(image + 2, (uint16_t)count);
    put_u16(image + 16, 0);
    size_t raw = headers;
    size_t idx = 0;
    memcpy(image + 20 + idx * 40, ".text", 5);
    put_u32(image + 20 + idx * 40 + 16, 4);
    put_u32(image + 20 + idx * 40 + 20, (uint32_t)raw);
    put_u32(image + 20 + idx * 40 + 36, 0x60000020u);
    image[raw] = 0xc3;
    raw += 4;
    idx++;
    if (include_debug) {
        memcpy(image + 20 + idx * 40, ".debug$S", 8);
        put_u32(image + 20 + idx * 40 + 16, 4);
        put_u32(image + 20 + idx * 40 + 20, (uint32_t)raw);
        put_u32(image + 20 + idx * 40 + 36, 0x42300040u);
        raw += 4;
        idx++;
    }
    if (include_pdata) {
        memcpy(image + 20 + idx * 40, ".pdata", 6);
        put_u32(image + 20 + idx * 40 + 16, 4);
        put_u32(image + 20 + idx * 40 + 20, (uint32_t)raw);
        put_u32(image + 20 + idx * 40 + 36, 0x40000040u);
        raw += 4;
        idx++;
    }
    write_file(path, image, total);
    free(image);
}

static void check_loader_coff_discardable(const char* directory) {
    char path[1024];
    assert(snprintf(path, sizeof(path), "%s/debug.obj", directory) < (int)sizeof(path));
    build_coff_sections(path, 1, 0);
    ArkLinkUnit* unit = NULL;
    assert(ark_link_load_coff(path, &unit) == ARK_LINK_OK);
    assert(unit && unit->section_count == 1);
    assert(strcmp(unit->sections[0].name, ".text") == 0);
    ark_link_unit_destroy(unit);

    assert(snprintf(path, sizeof(path), "%s/pdata.obj", directory) < (int)sizeof(path));
    build_coff_sections(path, 1, 1);
    unit = NULL;
    assert(ark_link_load_coff(path, &unit) == ARK_LINK_OK);
    assert(unit && unit->section_count == 2);
    assert(strcmp(unit->sections[1].name, ".pdata") == 0);
    ark_link_unit_destroy(unit);
}

static void check_loader_growth_overflow(void) {
    uint8_t* data = calloc(1, 4);
    assert(data);
    ArkLinkUnit* unit = ark_link_unit_create("growth");
    assert(unit);
    ArkSectionDesc desc = {.name = ".text", .data = data, .size = 4, .alignment = 1};
    unit->section_count = SIZE_MAX / sizeof(ArkLinkSection);
    assert(ark_link_unit_add_section(unit, &desc) == NULL);
    unit->section_count = 0;
    ArkSymbolDesc symbol = {.name = "s"};
    unit->symbol_count = SIZE_MAX / sizeof(ArkSymbolDesc);
    assert(ark_link_unit_add_symbol(unit, &symbol) == 0);
    unit->symbol_count = 0;
    ArkRelocationDesc reloc = {0};
    unit->relocations.count = SIZE_MAX / sizeof(ArkRelocationDesc);
    assert(ark_link_unit_add_reloc(unit, &reloc) == 0);
    unit->relocations.count = 0;
    ArkLinkSection* section = ark_link_unit_add_section(unit, &desc);
    assert(section);
    section->reloc_capacity = SIZE_MAX / 2 + 1;
    section->reloc_count = section->reloc_capacity;
    assert(ark_link_section_add_reloc(section, &reloc) == 0);
    section->reloc_capacity = 0;
    section->reloc_count = 0;
    assert(ark_link_section_add_reloc(section, &reloc) == 1);
    ark_link_unit_destroy(unit);
}

static size_t build_manifest(uint8_t* buf, uint32_t array_element) {
    size_t pos = 0;
    memcpy(buf, "KRTDBG3", 8);
    pos = 8;
    put_u32(buf + pos, 3);
    pos += 4;
    put_u32(buf + pos, 1);
    pos += 4;
    put_u32(buf + pos, 2);
    pos += 4;
    put_u32(buf + pos, 0);
    pos += 4;
    put_u32(buf + pos, 0);
    pos += 4;
    put_u32(buf + pos, 0);
    pos += 4;
    put_u32(buf + pos, 5);
    pos += 4;
    memcpy(buf + pos, "a.krt", 5);
    pos += 5;
    put_u32(buf + pos, 1);
    pos += 4;
    put_u32(buf + pos, 1);
    pos += 4;
    put_u32(buf + pos, 4);
    pos += 4;
    put_u32(buf + pos, 5);
    pos += 4;
    put_u32(buf + pos, 0);
    pos += 4;
    put_u32(buf + pos, 0);
    pos += 4;
    put_u32(buf + pos, 3);
    pos += 4;
    memcpy(buf + pos, "i32", 3);
    pos += 3;
    put_u32(buf + pos, 0);
    pos += 4;
    put_u32(buf + pos, 2);
    pos += 4;
    put_u32(buf + pos, 4);
    pos += 4;
    put_u32(buf + pos, 4);
    pos += 4;
    put_u32(buf + pos, 0);
    pos += 4;
    put_u32(buf + pos, array_element);
    pos += 4;
    put_u32(buf + pos, 4);
    pos += 4;
    put_u32(buf + pos, 3);
    pos += 4;
    memcpy(buf + pos, "arr", 3);
    pos += 3;
    put_u32(buf + pos, 0);
    pos += 4;
    put_u32(buf + 28, (uint32_t)pos);
    return pos;
}

static ArkLinkUnit* build_debug_unit(const uint8_t* manifest, size_t manifest_size) {
    ArkLinkUnit* unit = ark_link_unit_create("debug.kro");
    assert(unit);
    uint8_t* code = calloc(1, 16);
    assert(code);
    ArkSectionDesc code_desc = {
        .name = ".text", .data = code, .size = 16, .alignment = 16, .flags = ARK_SECTION_READ | ARK_SECTION_EXEC};
    ArkLinkSection* code_sec = ark_link_unit_add_section(unit, &code_desc);
    assert(code_sec);
    code_sec->kind = ARK_SECTION_CODE;
    uint8_t* rodata = malloc(manifest_size);
    assert(rodata);
    memcpy(rodata, manifest, manifest_size);
    ArkSectionDesc ro_desc = {
        .name = ".rodata", .data = rodata, .size = manifest_size, .alignment = 8, .flags = ARK_SECTION_READ};
    ArkLinkSection* ro_sec = ark_link_unit_add_section(unit, &ro_desc);
    assert(ro_sec);
    ro_sec->kind = ARK_SECTION_RODATA;
    ArkSymbolDesc marker = {.name = "_KRT_DEBUG3_MANIFEST",
                            .value = 0,
                            .size = (uint32_t)manifest_size,
                            .section_index = 2,
                            .type = ARK_SYM_OBJECT,
                            .binding = ARK_BIND_LOCAL};
    assert(ark_link_unit_add_symbol(unit, &marker));
    return unit;
}

static void check_debug_manifest_classification(int pe, const uint8_t* manifest, size_t manifest_size,
                                                ArkLinkResult expected) {
    ArkLinkUnit* unit = build_debug_unit(manifest, manifest_size);
    ArkSectionBuffer sections[2] = {
        {.data = (uint8_t*)unit->sections[0].data,
         .size = unit->sections[0].size,
         .kind = ARK_SECTION_CODE,
         .flags = ARK_SECTION_READ | ARK_SECTION_EXEC,
         .alignment = 16},
        {.data = (uint8_t*)unit->sections[1].data,
         .size = unit->sections[1].size,
         .kind = ARK_SECTION_RODATA,
         .flags = ARK_SECTION_READ,
         .alignment = 8},
    };
    ArkBackendInput input = {.sections = sections,
                             .section_count = 2,
                             .entry_section = 0,
                             .output_type = ARK_OUTPUT_EXECUTABLE,
                             .image_base = pe ? 0x140000000ull : 0x400000ull};
    ArkBackendOutput output = {0};
    char dummy = 0;
    ArkLinkResult result = pe ? ark_backend_pe_link((ArkLinkContext*)&dummy, &input, &output)
                              : ark_backend_elf_link(NULL, &input, &output);
    assert(result == ARK_LINK_OK);
    uint8_t* data_before = output.data;
    size_t size_before = output.size;
    ArkLinkUnit* units[] = {unit};
    result = pe ? ark_debug_append_pe(units, 1, &output) : ark_debug_append_elf(units, 1, &output);
    assert(result == expected);
    if (expected == ARK_LINK_OK) {
        assert(output.size > size_before);
    } else {
        assert(output.data == data_before && output.size == size_before);
    }
    free(output.data);
    free(output.section_maps);
    ark_link_unit_destroy(unit);
}

static void check_elf_absolute_export_no_stderr(void) {
    uint8_t code[16] = {0};
    ArkSectionBuffer section = {.data = code,
                                .size = sizeof(code),
                                .kind = ARK_SECTION_CODE,
                                .flags = ARK_SECTION_READ | ARK_SECTION_EXEC,
                                .alignment = 16};
    ArkExportEntry export_entry = {.name = "abs_sym", .section_index = UINT32_MAX, .value = 0x1234, .is_function = 1};
    ArkBackendInput input = {.sections = &section,
                             .section_count = 1,
                             .entry_section = 0,
                             .exports = &export_entry,
                             .export_count = 1,
                             .output_type = ARK_OUTPUT_EXECUTABLE,
                             .image_base = 0x400000};
    fflush(stderr);
    int saved = dup(STDERR_FILENO);
    FILE* capture = tmpfile();
    assert(saved >= 0 && capture);
    assert(dup2(fileno(capture), STDERR_FILENO) >= 0);
    ArkBackendOutput output = {0};
    ArkLinkResult result = ark_backend_elf_link(NULL, &input, &output);
    fflush(stderr);
    assert(dup2(saved, STDERR_FILENO) >= 0);
    close(saved);
    fseek(capture, 0, SEEK_END);
    long captured = ftell(capture);
    fseek(capture, 0, SEEK_SET);
    char message[512] = {0};
    if (captured > 0) {
        size_t length = (size_t)captured < sizeof(message) - 1 ? (size_t)captured : sizeof(message) - 1;
        assert(fread(message, 1, length, capture) == length);
    }
    fclose(capture);
    assert(result == ARK_LINK_OK);
    assert(strstr(message, "has no layout") == NULL);
    const Elf64_Ehdr* header = (const Elf64_Ehdr*)output.data;
    const Elf64_Shdr* shdrs = (const Elf64_Shdr*)(output.data + header->e_shoff);
    const Elf64_Shdr* symtab = NULL;
    for (size_t i = 0; i < header->e_shnum; i++) {
        if (shdrs[i].sh_type == 2) {
            symtab = &shdrs[i];
            break;
        }
    }
    assert(symtab);
    const Elf64_Sym* symbols = (const Elf64_Sym*)(output.data + symtab->sh_offset);
    size_t symbol_count = (size_t)(symtab->sh_size / sizeof(Elf64_Sym));
    const char* strtab = (const char*)(output.data + shdrs[symtab->sh_link].sh_offset);
    int found = 0;
    for (size_t i = 1; i < symbol_count; i++) {
        if (symbols[i].st_name && strcmp(strtab + symbols[i].st_name, "abs_sym") == 0) {
            assert(symbols[i].st_shndx == 0xfff1);
            assert(symbols[i].st_value == 0x1234);
            found = 1;
        }
    }
    assert(found);
    free(output.data);
    free(output.section_maps);
}

int main(int argc, char** argv) {
    assert(argc == 2);
    check_dynamic_elf_phdr_and_bss();
    check_dynamic_error_status();
    check_pe_base_of_code();
    check_pe_coalesce_no_partial_mutation();
    check_pe_export_ordinal_limit();
    check_pe_null_import_validation();
    check_pe_section_names();
    check_pe_unwind_validation();
    check_reloc_process_all_validation();
    check_session_errors_and_overflow();
    check_static_got_validation();
    check_loader_elf_context_and_out_unit(argv[1]);
    check_loader_kro_validation(argv[1]);
    check_loader_coff_discardable(argv[1]);
    check_loader_growth_overflow();
    uint8_t manifest[256];
    size_t valid_size = build_manifest(manifest, 1);
    check_debug_manifest_classification(0, manifest, valid_size, ARK_LINK_OK);
    check_debug_manifest_classification(1, manifest, valid_size, ARK_LINK_OK);
    size_t invalid_size = build_manifest(manifest, 0);
    check_debug_manifest_classification(0, manifest, invalid_size, ARK_LINK_ERR_FORMAT);
    check_debug_manifest_classification(1, manifest, invalid_size, ARK_LINK_ERR_FORMAT);
    check_elf_absolute_export_no_stderr();
    puts("ArkLink W3 regression checks passed");
    return 0;
}
