/* Regression checks for ArkLink W4 header, layout and diagnostic fixes. */
#include "ArkLink/Arklink.h"
#include "ArkLink/Backend.h"
#include "ArkLink/BackendElf.h"
#include "ArkLink/Context.h"
#include "ArkLink/ElfFormat.h"
#include "ArkLink/ForeignImports.h"
#include "ArkLink/Loader.h"
#include "ArkLink/NativeAbi.h"
#include "ArkLink/Resolver.h"
#include "ArkLink/SessionInternal.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void put_u32(uint8_t* p, uint32_t v) {
    memcpy(p, &v, sizeof(v));
}

static void write_file(const char* path, const uint8_t* data, size_t size) {
    FILE* file = fopen(path, "wb");
    assert(file);
    assert(fwrite(data, 1, size, file) == size);
    assert(fclose(file) == 0);
}

static void check_elf_format_header(void) {
    assert(sizeof(Elf64_Ehdr) == 64 && sizeof(Elf64_Phdr) == 56 && sizeof(Elf64_Shdr) == 64);
    assert(sizeof(Elf64_Sym) == 24 && sizeof(Elf64_Rela) == 24 && sizeof(Elf64_Dyn) == 16);
    assert(EM_AARCH64 == 183 && PT_PHDR == 6 && PT_TLS == 7 && SHT_TLS == 17);
    assert(ELF_ST_INFO(1, 2) == 0x12 && ELF_ST_BIND(0x21) == 2 && ELF_ST_TYPE(0x21) == 1);
    assert(ELF_R_INFO(3, 4) == (((uint64_t)3 << 32) | 4));
    assert(ELF_R_SYM(ELF_R_INFO(3, 4)) == 3 && ELF_R_TYPE(ELF_R_INFO(3, 4)) == 4);
    Elf64_Dyn dyn = {0};
    dyn.d_un.d_val = 7;
    assert(dyn.d_un.d_ptr == 7);
}

static void check_static_header_not_writable(void) {
    uint8_t data[16] = {1, 2, 3, 4};
    ArkSectionBuffer data_section = {.data = data, .size = sizeof(data), .kind = ARK_SECTION_DATA, .alignment = 8};
    ArkBackendInput input = {
        .sections = &data_section, .section_count = 1, .entry_section = 0, .output_type = ARK_OUTPUT_EXECUTABLE};
    ArkBackendOutput output = {0};
    assert(ark_backend_elf_link(NULL, &input, &output) == ARK_LINK_OK);
    const Elf64_Ehdr* header = (const Elf64_Ehdr*)output.data;
    const Elf64_Phdr* programs = (const Elf64_Phdr*)(output.data + header->e_phoff);
    const Elf64_Phdr* header_load = NULL;
    const Elf64_Phdr* data_load = NULL;
    uint64_t data_address = output.image_base + output.section_maps[0].rva;
    for (size_t i = 0; i < header->e_phnum; i++) {
        const Elf64_Phdr* p = &programs[i];
        if (p->p_type != PT_LOAD) {
            continue;
        }
        if (p->p_offset == 0) {
            header_load = p;
        }
        if (data_address >= p->p_vaddr && data_address + sizeof(data) <= p->p_vaddr + p->p_memsz) {
            data_load = p;
        }
    }
    assert(header_load && data_load);
    assert((header_load->p_flags & PF_W) == 0);
    assert((header_load->p_flags & PF_R) != 0);
    assert(data_load != header_load);
    assert((data_load->p_flags & (PF_R | PF_W)) == (PF_R | PF_W));
    free(output.data);
    free(output.section_maps);

    ArkSectionBuffer bss_section = {.size = 32, .kind = ARK_SECTION_BSS, .alignment = 16};
    input.sections = &bss_section;
    output = (ArkBackendOutput){0};
    assert(ark_backend_elf_link(NULL, &input, &output) == ARK_LINK_OK);
    header = (const Elf64_Ehdr*)output.data;
    programs = (const Elf64_Phdr*)(output.data + header->e_phoff);
    header_load = NULL;
    for (size_t i = 0; i < header->e_phnum; i++) {
        if (programs[i].p_type == PT_LOAD && programs[i].p_offset == 0) {
            header_load = &programs[i];
        }
    }
    assert(header_load && (header_load->p_flags & PF_W) == 0);
    free(output.data);
    free(output.section_maps);

    uint8_t code[16] = {0xc3};
    ArkSectionBuffer code_section = {.data = code, .size = sizeof(code), .kind = ARK_SECTION_CODE, .alignment = 16};
    input.sections = &code_section;
    output = (ArkBackendOutput){0};
    assert(ark_backend_elf_link(NULL, &input, &output) == ARK_LINK_OK);
    header = (const Elf64_Ehdr*)output.data;
    programs = (const Elf64_Phdr*)(output.data + header->e_phoff);
    header_load = NULL;
    for (size_t i = 0; i < header->e_phnum; i++) {
        if (programs[i].p_type == PT_LOAD && programs[i].p_offset == 0) {
            header_load = &programs[i];
        }
    }
    assert(header_load && (header_load->p_flags & PF_W) == 0);
    free(output.data);
    free(output.section_maps);
}

static void check_context_diagnostics(void) {
    ArkLinkContext* ctx = ark_context_create(ARK_LINK_TARGET_ELF);
    assert(ctx);
    assert(strcmp(ark_context_error(ctx), "") == 0);
    assert(strcmp(ark_context_error(NULL), "") == 0);
    ark_context_set_error(ctx, "first");
    assert(strcmp(ark_context_error(ctx), "first") == 0);
    ark_context_set_error(ctx, NULL);
    assert(strcmp(ark_context_error(ctx), "") == 0);

    uint8_t* manifest = calloc(1, 8);
    assert(manifest);
    ArkSectionDesc section_desc = {
        .name = ".rodata", .data = manifest, .size = 8, .alignment = 8, .flags = ARK_SECTION_READ};
    ArkLinkUnit* unit = ark_link_unit_create("ffi.kro");
    assert(unit);
    assert(ark_link_unit_add_section(unit, &section_desc) != NULL);
    unit->sections[0].kind = ARK_SECTION_RODATA;
    ArkSymbolDesc marker = {.name = "_KRT_FFI1_IMPORTS",
                            .value = 0,
                            .size = 8,
                            .section_index = 1,
                            .type = ARK_SYM_OBJECT,
                            .binding = ARK_BIND_LOCAL};
    assert(ark_link_unit_add_symbol(unit, &marker));
    assert(ark_foreign_imports_attach(ctx, unit) == ARK_LINK_ERR_FORMAT);
    assert(strstr(ark_context_error(ctx), "E_FFI_IMPORT") != NULL);
    assert(strstr(ark_context_error(ctx), "invalid manifest bounds") != NULL);
    ark_link_unit_destroy(unit);

    manifest = calloc(1, 8);
    assert(manifest);
    section_desc.data = manifest;
    ArkLinkUnit* abi_unit = ark_link_unit_create("abi.kro");
    assert(abi_unit);
    assert(ark_link_unit_add_section(abi_unit, &section_desc) != NULL);
    abi_unit->sections[0].kind = ARK_SECTION_RODATA;
    ArkSymbolDesc abi_marker = {.name = "_KRT_ABI2_MANIFEST",
                                .value = 0,
                                .size = 8,
                                .section_index = 1,
                                .type = ARK_SYM_OBJECT,
                                .binding = ARK_BIND_LOCAL};
    assert(ark_link_unit_add_symbol(abi_unit, &abi_marker));
    assert(ark_native_abi_validate(ctx, &abi_unit, 1) == ARK_LINK_ERR_FORMAT);
    assert(strstr(ark_context_error(ctx), "E_ABI_MANIFEST") != NULL);
    ArkResolverPlan plan = {0};
    assert(ark_resolver_resolve(ctx, &abi_unit, 1, &plan) == ARK_LINK_ERR_FORMAT);
    assert(strstr(ark_context_error(ctx), "E_ABI_MANIFEST") != NULL);

    char dummy = 0;
    assert(ark_native_abi_validate((ArkLinkContext*)&dummy, &abi_unit, 1) == ARK_LINK_ERR_FORMAT);
    assert(ark_resolver_resolve((ArkLinkContext*)&dummy, &abi_unit, 1, &plan) == ARK_LINK_ERR_FORMAT);
    ark_link_unit_destroy(abi_unit);
    ark_context_destroy(ctx);
}

static void build_kro_undefined(const char* path) {
    const size_t header_size = 68;
    const size_t text_size = 4;
    const size_t sym_count = 1;
    const size_t reloc_count = 1;
    const char* name = "missing_fn";
    const size_t strtab_size = strlen(name) + 1;
    const size_t text_off = header_size;
    const size_t sym_off = text_off + text_size;
    const size_t reloc_off = sym_off + sym_count * 32;
    const size_t str_off = reloc_off + reloc_count * 16;
    const size_t total = str_off + strtab_size;
    uint8_t* image = calloc(1, total);
    assert(image);
    put_u32(image + 0, 0x004F524B);
    put_u32(image + 4, 2);
    put_u32(image + 16, (uint32_t)text_size);
    put_u32(image + 32, (uint32_t)reloc_count);
    put_u32(image + 48, 8);
    put_u32(image + 52, (uint32_t)sym_count);
    put_u32(image + 56, (uint32_t)strtab_size);
    put_u32(image + 60, (uint32_t)reloc_count);
    put_u32(image + 64, 0x8664u);
    image[text_off] = 0xc3;
    put_u32(image + sym_off + 0, 0);
    put_u32(image + sym_off + 4, 0);
    put_u32(image + sym_off + 8, 0);
    put_u32(image + sym_off + 12, 0);
    put_u32(image + sym_off + 16, 1);
    put_u32(image + sym_off + 20, 1);
    put_u32(image + sym_off + 24, 0);
    put_u32(image + sym_off + 28, 0);
    put_u32(image + reloc_off + 0, 0);
    put_u32(image + reloc_off + 4, 0);
    put_u32(image + reloc_off + 8, 1);
    put_u32(image + reloc_off + 12, 0);
    memcpy(image + str_off, name, strtab_size);
    write_file(path, image, total);
    free(image);
}

static void build_kro_rodata_manifest(const char* path) {
    const size_t header_size = 68;
    const size_t rodata_size = 8;
    const size_t sym_count = 1;
    const char* name = "_KRT_FFI1_IMPORTS";
    const size_t strtab_size = strlen(name) + 1;
    const size_t rodata_off = header_size;
    const size_t sym_off = rodata_off + rodata_size;
    const size_t str_off = sym_off + sym_count * 32;
    const size_t total = str_off + strtab_size;
    uint8_t* image = calloc(1, total);
    assert(image);
    put_u32(image + 0, 0x004F524B);
    put_u32(image + 4, 2);
    put_u32(image + 20, (uint32_t)rodata_size);
    put_u32(image + 48, 8);
    put_u32(image + 52, (uint32_t)sym_count);
    put_u32(image + 56, (uint32_t)strtab_size);
    put_u32(image + 64, 0x8664u);
    put_u32(image + sym_off + 0, 0);
    put_u32(image + sym_off + 4, 0);
    put_u32(image + sym_off + 8, (uint32_t)rodata_size);
    put_u32(image + sym_off + 12, 2);
    put_u32(image + sym_off + 16, 0);
    put_u32(image + sym_off + 20, 2);
    put_u32(image + sym_off + 24, 0);
    put_u32(image + sym_off + 28, 0);
    memcpy(image + str_off, name, strtab_size);
    write_file(path, image, total);
    free(image);
}

static void check_session_diagnostics(const char* directory) {
    char kro_path[1024];
    char out_path[1024];
    assert(snprintf(kro_path, sizeof(kro_path), "%s/undefined.kro", directory) < (int)sizeof(kro_path));
    assert(snprintf(out_path, sizeof(out_path), "%s/undefined.out", directory) < (int)sizeof(out_path));
    build_kro_undefined(kro_path);
    ArkLinkSession* session = arklink_session_create();
    assert(session);
    assert(arklink_session_set_target(session, ARK_LINK_TARGET_ELF) == ARK_LINK_OK);
    assert(arklink_session_set_output(session, out_path) == ARK_LINK_OK);
    assert(arklink_session_add_input(session, kro_path) == ARK_LINK_OK);
    assert(arklink_session_link(session) == ARK_LINK_ERR_UNRESOLVED_SYMBOL);
    assert(strstr(arklink_session_get_error(session), "Undefined symbol: missing_fn") != NULL);
    arklink_session_destroy(session);

    assert(snprintf(kro_path, sizeof(kro_path), "%s/ffi.kro", directory) < (int)sizeof(kro_path));
    build_kro_rodata_manifest(kro_path);
    session = arklink_session_create();
    assert(session);
    assert(arklink_session_set_target(session, ARK_LINK_TARGET_ELF) == ARK_LINK_OK);
    assert(arklink_session_set_output(session, out_path) == ARK_LINK_OK);
    assert(arklink_session_add_input(session, kro_path) == ARK_LINK_OK);
    assert(arklink_session_link(session) == ARK_LINK_ERR_FORMAT);
    assert(strstr(arklink_session_get_error(session), "E_FFI_IMPORT") != NULL);
    assert(strstr(arklink_session_get_error(session), "invalid manifest bounds") != NULL);
    arklink_session_destroy(session);
}

int main(int argc, char** argv) {
    assert(argc == 2);
    check_elf_format_header();
    check_static_header_not_writable();
    check_context_diagnostics();
    check_session_diagnostics(argv[1]);
    puts("ArkLink W4 regression checks passed");
    return 0;
}
