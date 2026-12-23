/* Regression checks for ArkLink W2 fixes and needs-decision items. */
#include "ArkLink/Arklink.h"
#include "ArkLink/Backend.h"
#include "ArkLink/Debug.h"
#include "ArkLink/ElfFormat.h"
#include "ArkLink/Loader.h"
#include "ArkLink/Resolver.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

static void check_buffer_and_relocations(void) {
    ArkBuffer* buf = ark_buffer_create(8, 0);
    assert(buf);
    assert(ark_buffer_append(buf, NULL, 0) == 0);
    assert(ark_buffer_append(buf, "ab", 2) == 0);
    assert(ark_buffer_append(buf, NULL, 0) == 2);
    assert(ark_buffer_append(buf, "x", 0) == 2);
    assert(buf->size == 2);
    assert(ark_buffer_append(buf, NULL, 3) == 2);
    assert(buf->size == 5 && buf->data[2] == 0 && buf->data[4] == 0);
    assert(ark_buffer_append(NULL, "x", 1) == SIZE_MAX);
    ark_buffer_destroy(buf);

    uint8_t insn[4] = {0};
    uint64_t p = 0x400000;
    ArkRelocProcessor proc = {.action = ARK_RELOC_APPLY_AARCH64_CALL26, .field_size = ARK_RELOC_FIELD_32, .offset = 0};
    proc.symbol_value = p + 0x100;
    assert(ark_reloc_apply_elf(insn, sizeof(insn), &proc, p) == 0);
    uint32_t word = 0;
    memcpy(&word, insn, 4);
    assert((word & 0x03FFFFFFu) == (0x100u >> 2));
    proc.symbol_value = p + 134217724;
    assert(ark_reloc_apply_elf(insn, sizeof(insn), &proc, p) == 0);
    proc.symbol_value = p + 134217728;
    assert(ark_reloc_apply_elf(insn, sizeof(insn), &proc, p) == -1);
    proc.symbol_value = p - 134217728;
    assert(ark_reloc_apply_elf(insn, sizeof(insn), &proc, p) == 0);
    proc.symbol_value = p - 134217732;
    assert(ark_reloc_apply_elf(insn, sizeof(insn), &proc, p) == -1);
    proc.symbol_value = p + 2;
    assert(ark_reloc_apply_elf(insn, sizeof(insn), &proc, p) == -1);

    proc.action = ARK_RELOC_APPLY_AARCH64_ADRP;
    proc.symbol_value = p + ((uint64_t)1048575 << 12);
    assert(ark_reloc_apply_elf(insn, sizeof(insn), &proc, p) == 0);
    proc.symbol_value = p + ((uint64_t)1048576 << 12);
    assert(ark_reloc_apply_elf(insn, sizeof(insn), &proc, p) == -1);
    proc.symbol_value = p - ((uint64_t)1048576 << 12);
    assert(ark_reloc_apply_elf(insn, sizeof(insn), &proc, p) == 0);
    proc.symbol_value = p - ((uint64_t)1048577 << 12);
    assert(ark_reloc_apply_elf(insn, sizeof(insn), &proc, p) == -1);
}

static void check_layout_defaults_and_unknown(void) {
    uint8_t code[4] = {0};
    ArkSectionBuffer sec = {.data = code, .size = sizeof(code), .kind = ARK_SECTION_CODE, .alignment = 0};
    ArkBackendInput input = {.sections = &sec, .section_count = 1};
    ArkImageLayout* layout = ark_layout_create(&input, 0, 0);
    assert(layout);
    assert(layout->section_alignment == 0x1000 && layout->file_alignment == 0x200);
    assert(layout->headers_size == 0x1000);
    assert(layout->sections[0].alignment == 0x1000);
    assert(layout->sections[0].virtual_address >= layout->image_base + 0x1000);
    assert(layout->sections[0].file_offset >= 0x1000);
    assert(layout->file_size >= 0x1000);
    ark_layout_destroy(layout);

    ArkBackendInput empty = {0};
    layout = ark_layout_create(&empty, 0, 0);
    assert(layout && layout->headers_size == 0x1000 && layout->file_size == 0x1000 && layout->image_size == 0x1000);
    ark_layout_destroy(layout);

    ArkSectionBuffer unknown = {.data = code, .size = sizeof(code), .kind = ARK_SECTION_UNKNOWN, .alignment = 16};
    ArkBackendInput uinput = {.sections = &unknown, .section_count = 1};
    layout = ark_layout_create(&uinput, 0x1000, 0x200);
    assert(layout && layout->sections[0].segment_type == ARK_SEGMENT_DATA);
    ark_layout_destroy(layout);
    ArkBackendOutput out = {0};
    assert(ark_backend_elf_link(NULL, &uinput, &out) == ARK_LINK_ERR_FORMAT);
    assert(!out.data && !out.section_maps && !out.size && !out.section_count);
    char dummy = 0;
    ArkBackendInput pinput = {.sections = &unknown,
                              .section_count = 1,
                              .entry_section = 0,
                              .output_type = ARK_OUTPUT_EXECUTABLE,
                              .image_base = 0x140000000};
    assert(ark_backend_pe_link((ArkLinkContext*)&dummy, &pinput, &out) == ARK_LINK_OK);
    free(out.data);
    free(out.section_maps);
}

static void check_input_validation(void) {
    uint8_t code[16] = {0};
    ArkSectionBuffer sec = {.data = code, .size = sizeof(code), .kind = ARK_SECTION_CODE, .alignment = 16};
    ArkBackendInput input = {0};
    ArkBackendOutput out = {0};
    input.section_count = 1;
    assert(ark_backend_elf_link(NULL, &input, &out) == ARK_LINK_ERR_INVALID_ARGUMENT);
    input.sections = &sec;
    input.reloc_count = 1;
    assert(ark_backend_elf_link(NULL, &input, &out) == ARK_LINK_ERR_INVALID_ARGUMENT);
    input.reloc_count = 0;
    input.import_count = 1;
    assert(ark_backend_elf_link(NULL, &input, &out) == ARK_LINK_ERR_INVALID_ARGUMENT);
    input.import_count = 0;
    input.export_count = 1;
    assert(ark_backend_elf_link(NULL, &input, &out) == ARK_LINK_ERR_INVALID_ARGUMENT);

    ArkBackendInput dyn = {.sections = &sec, .section_count = 1, .output_type = ARK_OUTPUT_SHARED_LIB};
    assert(ark_backend_elf_dynamic_link(NULL, &dyn, &out) == ARK_LINK_OK);
    free(out.data);
    free(out.section_maps);
    out = (ArkBackendOutput){0};
    dyn.reloc_count = 1;
    assert(ark_backend_elf_dynamic_link(NULL, &dyn, &out) == ARK_LINK_ERR_INVALID_ARGUMENT);
    dyn.reloc_count = 0;
    dyn.import_count = 1;
    assert(ark_backend_elf_dynamic_link(NULL, &dyn, &out) == ARK_LINK_ERR_INVALID_ARGUMENT);
    dyn.import_count = 0;
    dyn.export_count = 1;
    assert(ark_backend_elf_dynamic_link(NULL, &dyn, &out) == ARK_LINK_ERR_INVALID_ARGUMENT);
    dyn.export_count = 0;
    dyn.sections = NULL;
    assert(ark_backend_elf_dynamic_link(NULL, &dyn, &out) == ARK_LINK_ERR_INVALID_ARGUMENT);
    dyn.sections = &sec;
    dyn.output_type = ARK_OUTPUT_EXECUTABLE;
    dyn.entry_section = 1;
    assert(ark_backend_elf_dynamic_link(NULL, &dyn, &out) == ARK_LINK_ERR_FORMAT);
    ArkSectionBuffer badsec = {.data = NULL, .size = 4, .kind = ARK_SECTION_CODE, .alignment = 16};
    dyn.sections = &badsec;
    dyn.entry_section = 0;
    assert(ark_backend_elf_dynamic_link(NULL, &dyn, &out) == ARK_LINK_ERR_INVALID_ARGUMENT);
    ArkImportEntry badimp = {.module = "m.dll", .symbol = NULL, .is_function = 1};
    dyn.sections = &sec;
    dyn.imports = &badimp;
    dyn.import_count = 1;
    assert(ark_backend_elf_dynamic_link(NULL, &dyn, &out) == ARK_LINK_ERR_INVALID_ARGUMENT);
    ArkExportEntry badexp = {.name = NULL};
    dyn.imports = NULL;
    dyn.import_count = 0;
    dyn.exports = &badexp;
    dyn.export_count = 1;
    assert(ark_backend_elf_dynamic_link(NULL, &dyn, &out) == ARK_LINK_ERR_INVALID_ARGUMENT);

    char dummy = 0;
    ArkBackendInput pe = {0};
    pe.section_count = 1;
    assert(ark_backend_pe_link((ArkLinkContext*)&dummy, &pe, &out) == ARK_LINK_ERR_INVALID_ARGUMENT);
    pe.sections = &sec;
    pe.import_count = 1;
    assert(ark_backend_pe_link((ArkLinkContext*)&dummy, &pe, &out) == ARK_LINK_ERR_INVALID_ARGUMENT);
    pe.import_count = 0;
    pe.export_count = 1;
    assert(ark_backend_pe_link((ArkLinkContext*)&dummy, &pe, &out) == ARK_LINK_ERR_INVALID_ARGUMENT);
    pe.export_count = 0;
    pe.reloc_count = 1;
    assert(ark_backend_pe_link((ArkLinkContext*)&dummy, &pe, &out) == ARK_LINK_ERR_INVALID_ARGUMENT);
}

static void check_pe_imports_absolute_and_coalesce(void) {
    char dummy = 0;
    uint8_t code[32] = {0};
    ArkSectionBuffer sec = {.data = code,
                            .size = sizeof(code),
                            .kind = ARK_SECTION_CODE,
                            .flags = ARK_SECTION_READ | ARK_SECTION_EXEC,
                            .alignment = 16};
    ArkImportEntry imp = {.module = "data.dll", .symbol = "value", .is_function = 0};
    ArkResolverSymbol imp_sym = {
        .name = "value", .defined = 0, .section_index = 0, .import_module = "data.dll", .type = ARK_SYM_OBJECT};
    ArkResolverReloc imp_reloc = {
        .symbol = &imp_sym, .section_index = 0, .offset = 8, .type = ARK_RELOC_ABS64, .addend = 0};
    ArkBackendInput input = {.sections = &sec,
                             .section_count = 1,
                             .entry_section = 0,
                             .imports = &imp,
                             .import_count = 1,
                             .relocs = &imp_reloc,
                             .reloc_count = 1,
                             .image_base = 0x140000000,
                             .output_type = ARK_OUTPUT_EXECUTABLE};
    ArkBackendOutput out = {0};
    assert(ark_backend_pe_link((ArkLinkContext*)&dummy, &input, &out) == ARK_LINK_OK);
    assert(imp.iat_rva != 0);
    uint64_t field = 0;
    memcpy(&field, out.data + out.section_maps[0].file_offset + 8, 8);
    assert(field == out.image_base + imp.iat_rva);
    uint64_t slot = 0;
    uint32_t idata_index = 1;
    uint64_t slot_offset =
        (uint64_t)out.section_maps[idata_index].file_offset + (imp.iat_rva - out.section_maps[idata_index].rva);
    memcpy(&slot, out.data + slot_offset, 8);
    assert(slot != 0 && slot != field);

    ArkResolverSymbol abs_sym = {.name = "abs_const", .defined = 1, .section_index = UINT32_MAX, .value = 0x12345678};
    ArkResolverReloc abs_reloc = {
        .symbol = &abs_sym, .section_index = 0, .offset = 16, .type = ARK_RELOC_ABS64, .addend = 0};
    input.imports = NULL;
    input.import_count = 0;
    input.relocs = &abs_reloc;
    input.reloc_count = 1;
    ArkBackendOutput abs_out = {0};
    assert(ark_backend_pe_link((ArkLinkContext*)&dummy, &input, &abs_out) == ARK_LINK_OK);
    uint64_t abs_value = 0;
    memcpy(&abs_value, abs_out.data + abs_out.section_maps[0].file_offset + 16, 8);
    assert(abs_value == 0x12345678);
    free(abs_out.data);
    free(abs_out.section_maps);

    assert(ark_pe_coalesce_sections(NULL, &out) == ARK_LINK_ERR_INVALID_ARGUMENT);
    assert(ark_pe_coalesce_sections(&input, NULL) == ARK_LINK_ERR_INVALID_ARGUMENT);
    input.relocs = NULL;
    input.reloc_count = 1;
    assert(ark_pe_coalesce_sections(&input, &out) == ARK_LINK_ERR_INVALID_ARGUMENT);
    ArkResolverSymbol sym = {.section_index = 0, .defined = 1};
    ArkResolverReloc bad_reloc = {.symbol = &sym, .section_index = 99, .offset = 0, .type = ARK_RELOC_SECTION16};
    input.relocs = &bad_reloc;
    input.reloc_count = 1;
    assert(ark_pe_coalesce_sections(&input, &out) == ARK_LINK_ERR_FORMAT);
    free(out.data);
    free(out.section_maps);
}

static void build_elf_abs_object(const char* path) {
    enum { SHNUM = 6 };
    const char shstr[] = "\0.text\0.rela.text\0.symtab\0.strtab\0.shstrtab\0";
    const char strtab[] = "\0_start\0abs_const\0";
    const size_t text_off = sizeof(Elf64_Ehdr);
    const size_t text_size = 8;
    const size_t rela_off = text_off + text_size;
    const size_t rela_size = sizeof(Elf64_Rela);
    const size_t sym_off = rela_off + rela_size;
    const size_t sym_size = 3 * sizeof(Elf64_Sym);
    const size_t str_off = sym_off + sym_size;
    const size_t str_size = sizeof(strtab);
    const size_t shstr_off = str_off + str_size;
    const size_t shstr_size = sizeof(shstr);
    const size_t shoff = (shstr_off + shstr_size + 7) & ~(size_t)7;
    const size_t total = shoff + SHNUM * sizeof(Elf64_Shdr);
    uint8_t* image = calloc(1, total);
    assert(image);
    Elf64_Ehdr ehdr = {0};
    memcpy(ehdr.e_ident, ELFMAG, SELFMAG);
    ehdr.e_ident[EI_CLASS] = ELFCLASS64;
    ehdr.e_ident[EI_DATA] = ELFDATA2LSB;
    ehdr.e_ident[EI_VERSION] = EV_CURRENT;
    ehdr.e_type = 1;
    ehdr.e_machine = EM_X86_64;
    ehdr.e_version = EV_CURRENT;
    ehdr.e_shoff = shoff;
    ehdr.e_ehsize = sizeof(Elf64_Ehdr);
    ehdr.e_shentsize = sizeof(Elf64_Shdr);
    ehdr.e_shnum = SHNUM;
    ehdr.e_shstrndx = 5;
    memcpy(image, &ehdr, sizeof(ehdr));
    Elf64_Rela rela = {0, ELF64_R_INFO(2, R_X86_64_64), 0};
    memcpy(image + rela_off, &rela, sizeof(rela));
    Elf64_Sym syms[3] = {0};
    syms[1].st_name = 1;
    syms[1].st_info = ELF64_ST_INFO(1, 0);
    syms[1].st_shndx = 1;
    syms[2].st_name = 8;
    syms[2].st_info = ELF64_ST_INFO(1, 0);
    syms[2].st_shndx = 0xfff1;
    syms[2].st_value = 0x100;
    memcpy(image + sym_off, syms, sizeof(syms));
    memcpy(image + str_off, strtab, str_size);
    memcpy(image + shstr_off, shstr, shstr_size);
    Elf64_Shdr* sh = (Elf64_Shdr*)(image + shoff);
    sh[1] = (Elf64_Shdr){.sh_name = 1,
                         .sh_type = SHT_PROGBITS,
                         .sh_flags = SHF_ALLOC | SHF_EXECINSTR,
                         .sh_offset = text_off,
                         .sh_size = text_size,
                         .sh_addralign = 16};
    sh[2] = (Elf64_Shdr){.sh_name = 7,
                         .sh_type = SHT_RELA,
                         .sh_offset = rela_off,
                         .sh_size = rela_size,
                         .sh_link = 3,
                         .sh_info = 1,
                         .sh_addralign = 8,
                         .sh_entsize = sizeof(Elf64_Rela)};
    sh[3] = (Elf64_Shdr){.sh_name = 18,
                         .sh_type = 2,
                         .sh_offset = sym_off,
                         .sh_size = sym_size,
                         .sh_link = 4,
                         .sh_info = 1,
                         .sh_addralign = 8,
                         .sh_entsize = sizeof(Elf64_Sym)};
    sh[4] = (Elf64_Shdr){
        .sh_name = 26, .sh_type = SHT_STRTAB, .sh_offset = str_off, .sh_size = str_size, .sh_addralign = 1};
    sh[5] = (Elf64_Shdr){
        .sh_name = 34, .sh_type = SHT_STRTAB, .sh_offset = shstr_off, .sh_size = shstr_size, .sh_addralign = 1};
    write_file(path, image, total);
    free(image);
}

static void build_elf_discarded_object(const char* path) {
    enum { SHNUM = 7 };
    const char shstr[] = "\0.text\0.debug_info\0.rela.text\0.symtab\0.strtab\0.shstrtab\0";
    const char strtab[] = "\0debug_sym\0";
    const size_t text_off = sizeof(Elf64_Ehdr);
    const size_t text_size = 8;
    const size_t debug_off = text_off + text_size;
    const size_t debug_size = 4;
    const size_t rela_off = debug_off + debug_size;
    const size_t rela_size = sizeof(Elf64_Rela);
    const size_t sym_off = rela_off + rela_size;
    const size_t sym_size = 2 * sizeof(Elf64_Sym);
    const size_t str_off = sym_off + sym_size;
    const size_t str_size = sizeof(strtab);
    const size_t shstr_off = str_off + str_size;
    const size_t shstr_size = sizeof(shstr);
    const size_t shoff = (shstr_off + shstr_size + 7) & ~(size_t)7;
    const size_t total = shoff + SHNUM * sizeof(Elf64_Shdr);
    uint8_t* image = calloc(1, total);
    assert(image);
    Elf64_Ehdr ehdr = {0};
    memcpy(ehdr.e_ident, ELFMAG, SELFMAG);
    ehdr.e_ident[EI_CLASS] = ELFCLASS64;
    ehdr.e_ident[EI_DATA] = ELFDATA2LSB;
    ehdr.e_ident[EI_VERSION] = EV_CURRENT;
    ehdr.e_type = 1;
    ehdr.e_machine = EM_X86_64;
    ehdr.e_version = EV_CURRENT;
    ehdr.e_shoff = shoff;
    ehdr.e_ehsize = sizeof(Elf64_Ehdr);
    ehdr.e_shentsize = sizeof(Elf64_Shdr);
    ehdr.e_shnum = SHNUM;
    ehdr.e_shstrndx = 6;
    memcpy(image, &ehdr, sizeof(ehdr));
    Elf64_Rela rela = {0, ELF64_R_INFO(1, R_X86_64_64), 0};
    memcpy(image + rela_off, &rela, sizeof(rela));
    Elf64_Sym syms[2] = {0};
    syms[1].st_name = 1;
    syms[1].st_info = ELF64_ST_INFO(1, 0);
    syms[1].st_shndx = 2;
    memcpy(image + sym_off, syms, sizeof(syms));
    memcpy(image + str_off, strtab, str_size);
    memcpy(image + shstr_off, shstr, shstr_size);
    Elf64_Shdr* sh = (Elf64_Shdr*)(image + shoff);
    sh[1] = (Elf64_Shdr){.sh_name = 1,
                         .sh_type = SHT_PROGBITS,
                         .sh_flags = SHF_ALLOC | SHF_EXECINSTR,
                         .sh_offset = text_off,
                         .sh_size = text_size,
                         .sh_addralign = 16};
    sh[2] = (Elf64_Shdr){
        .sh_name = 7, .sh_type = SHT_PROGBITS, .sh_offset = debug_off, .sh_size = debug_size, .sh_addralign = 1};
    sh[3] = (Elf64_Shdr){.sh_name = 19,
                         .sh_type = SHT_RELA,
                         .sh_offset = rela_off,
                         .sh_size = rela_size,
                         .sh_link = 4,
                         .sh_info = 1,
                         .sh_addralign = 8,
                         .sh_entsize = sizeof(Elf64_Rela)};
    sh[4] = (Elf64_Shdr){.sh_name = 30,
                         .sh_type = 2,
                         .sh_offset = sym_off,
                         .sh_size = sym_size,
                         .sh_link = 5,
                         .sh_info = 1,
                         .sh_addralign = 8,
                         .sh_entsize = sizeof(Elf64_Sym)};
    sh[5] = (Elf64_Shdr){
        .sh_name = 38, .sh_type = SHT_STRTAB, .sh_offset = str_off, .sh_size = str_size, .sh_addralign = 1};
    sh[6] = (Elf64_Shdr){
        .sh_name = 46, .sh_type = SHT_STRTAB, .sh_offset = shstr_off, .sh_size = shstr_size, .sh_addralign = 1};
    write_file(path, image, total);
    free(image);
}

static void build_coff_abs_object(const char* path) {
    const size_t text_off = 60;
    const size_t text_size = 8;
    const size_t reloc_off = text_off + text_size;
    const size_t sym_off = reloc_off + 10;
    const size_t str_off = sym_off + 18;
    const size_t total = str_off + 4;
    uint8_t* image = calloc(1, total);
    assert(image);
    put_u16(image + 0, 0x8664);
    put_u16(image + 2, 1);
    put_u32(image + 8, (uint32_t)sym_off);
    put_u32(image + 12, 1);
    memcpy(image + 20, ".text", 5);
    put_u32(image + 20 + 16, (uint32_t)text_size);
    put_u32(image + 20 + 20, (uint32_t)text_off);
    put_u32(image + 20 + 24, (uint32_t)reloc_off);
    put_u16(image + 20 + 32, 1);
    put_u32(image + 20 + 36, 0x60000020u);
    put_u32(image + reloc_off, 0);
    put_u32(image + reloc_off + 4, 0);
    put_u16(image + reloc_off + 8, 1);
    memcpy(image + sym_off, "absval", 6);
    put_u32(image + sym_off + 8, 0x12345678u);
    put_u16(image + sym_off + 12, 0xFFFF);
    put_u16(image + sym_off + 14, 0);
    image[sym_off + 16] = 2;
    image[sym_off + 17] = 0;
    put_u32(image + str_off, 4);
    write_file(path, image, total);
    free(image);
}

static void build_kro_file(const char* path, uint32_t arch, const char* sym_name, uint32_t sym_section,
                           uint32_t binding, uint32_t type, uint32_t flags, uint32_t reloc_type, int with_reloc) {
    const size_t header_size = 68;
    const size_t text_size = 4;
    const size_t sym_count = 1;
    const size_t reloc_count = with_reloc ? 1 : 0;
    const size_t strtab_size = strlen(sym_name) + 1;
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
    put_u32(image + 64, arch);
    image[text_off] = 0xc3;
    put_u32(image + sym_off + 0, 0);
    put_u32(image + sym_off + 4, 0);
    put_u32(image + sym_off + 8, 0);
    put_u32(image + sym_off + 12, sym_section);
    put_u32(image + sym_off + 16, binding);
    put_u32(image + sym_off + 20, type);
    put_u32(image + sym_off + 24, flags);
    put_u32(image + sym_off + 28, 0);
    if (with_reloc) {
        put_u32(image + reloc_off + 0, 0);
        put_u32(image + reloc_off + 4, 0);
        put_u32(image + reloc_off + 8, reloc_type);
        put_u32(image + reloc_off + 12, 0);
    }
    memcpy(image + str_off, sym_name, strtab_size);
    write_file(path, image, total);
    free(image);
}

static void build_kro_empty(const char* path, uint32_t arch) {
    const size_t header_size = 68;
    const size_t text_size = 4;
    const size_t total = header_size + text_size;
    uint8_t* image = calloc(1, total);
    assert(image);
    put_u32(image + 0, 0x004F524B);
    put_u32(image + 4, 2);
    put_u32(image + 16, (uint32_t)text_size);
    put_u32(image + 48, 8);
    put_u32(image + 64, arch);
    image[header_size] = 0xc3;
    write_file(path, image, total);
    free(image);
}

static void check_elf_absolute_and_discarded(const char* directory) {
    char path[1024];
    char dummy = 0;
    assert(snprintf(path, sizeof(path), "%s/abs.elf", directory) < (int)sizeof(path));
    build_elf_abs_object(path);
    ArkLinkUnit* unit = NULL;
    assert(ark_link_load_elf(path, &unit) == ARK_LINK_OK);
    assert(unit && unit->symbol_count == 2);
    assert(unit->symbols[1].is_absolute && unit->symbols[1].value == 0x100);
    ArkLinkUnit* units[] = {unit};
    ArkResolverPlan plan = {0};
    assert(ark_resolver_resolve((ArkLinkContext*)&dummy, units, 1, &plan) == ARK_LINK_OK);
    assert(plan.symbols[1].defined && plan.symbols[1].section_index == UINT32_MAX && plan.symbols[1].value == 0x100);
    ArkBackendOutput out = {0};
    assert(ark_backend_elf_link(NULL, plan.backend_input, &out) == ARK_LINK_OK);
    uint64_t value = 0;
    memcpy(&value, out.data + out.section_maps[0].file_offset, 8);
    assert(value == 0x100);
    free(out.data);
    free(out.section_maps);
    ark_resolver_plan_destroy((ArkLinkContext*)&dummy, &plan);
    ark_link_unit_destroy(unit);

    assert(snprintf(path, sizeof(path), "%s/discarded.elf", directory) < (int)sizeof(path));
    build_elf_discarded_object(path);
    unit = NULL;
    assert(ark_link_load_elf(path, &unit) == ARK_LINK_OK);
    assert(unit && unit->symbol_count == 1 && unit->symbols[0].discarded);
    ArkResolverPlan bad = {0};
    assert(ark_resolver_resolve((ArkLinkContext*)&dummy, &unit, 1, &bad) == ARK_LINK_ERR_FORMAT);
    ark_link_unit_destroy(unit);
}

static void check_coff_absolute_and_mixed_arch(const char* directory) {
    char coff_path[1024];
    char elf_path[1024];
    char kro_path[1024];
    char dummy = 0;
    assert(snprintf(coff_path, sizeof(coff_path), "%s/abs.obj", directory) < (int)sizeof(coff_path));
    build_coff_abs_object(coff_path);
    ArkLinkUnit* coff_unit = NULL;
    assert(ark_link_load_coff(coff_path, &coff_unit) == ARK_LINK_OK);
    assert(coff_unit && coff_unit->arch == 0x8664u && coff_unit->symbol_count == 1);
    assert(coff_unit->symbols[0].is_absolute && coff_unit->symbols[0].value == 0x12345678u);
    ArkResolverPlan plan = {0};
    assert(ark_resolver_resolve((ArkLinkContext*)&dummy, &coff_unit, 1, &plan) == ARK_LINK_OK);
    assert(plan.symbols[0].defined && plan.symbols[0].section_index == UINT32_MAX);
    assert(plan.relocs[0].symbol == &plan.symbols[0]);
    ark_resolver_plan_destroy((ArkLinkContext*)&dummy, &plan);
    ark_link_unit_destroy(coff_unit);

    assert(snprintf(elf_path, sizeof(elf_path), "%s/abs.elf", directory) < (int)sizeof(elf_path));
    assert(snprintf(kro_path, sizeof(kro_path), "%s/arm64.kro", directory) < (int)sizeof(kro_path));
    build_kro_file(kro_path, 0xAA64u, "sym", 1, 1, 1, 0, 1, 0);
    ArkLinkUnit* elf_unit = NULL;
    ArkLinkUnit* kro_unit = NULL;
    assert(ark_link_load_elf(elf_path, &elf_unit) == ARK_LINK_OK);
    assert(elf_unit && elf_unit->arch == 0x8664u);
    assert(ark_link_load_kro(kro_path, &kro_unit) == ARK_LINK_OK);
    assert(kro_unit && kro_unit->arch == 0xAA64u);
    ArkLinkUnit* units[] = {elf_unit, kro_unit};
    ArkResolverPlan mixed = {0};
    assert(ark_resolver_resolve((ArkLinkContext*)&dummy, units, 2, &mixed) == ARK_LINK_ERR_FORMAT);
    ark_link_unit_destroy(elf_unit);
    ark_link_unit_destroy(kro_unit);
}

static void check_kro_validation(const char* directory) {
    char path[1024];
    assert(snprintf(path, sizeof(path), "%s/valid.kro", directory) < (int)sizeof(path));
    build_kro_file(path, 0x8664u, "sym", 1, 1, 1, 0, 1, 0);
    ArkLinkUnit* unit = NULL;
    assert(ark_link_load_kro(path, &unit) == ARK_LINK_OK);
    assert(unit && unit->symbol_count == 1 && unit->symbols[0].section_index == 1);
    ark_link_unit_destroy(unit);

    struct {
        uint32_t section;
        uint32_t binding;
        uint32_t type;
        uint32_t flags;
        uint32_t reloc_type;
        int with_reloc;
    } cases[] = {
        {5, 1, 1, 0, 1, 0}, {2, 1, 1, 0, 1, 0}, {1, 3, 1, 0, 1, 0},
        {1, 1, 4, 0, 1, 0}, {1, 1, 1, 2, 1, 0}, {1, 1, 1, 0, 0x10001u, 1},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        build_kro_file(path, 0x8664u, "sym", cases[i].section, cases[i].binding, cases[i].type, cases[i].flags,
                       cases[i].reloc_type, cases[i].with_reloc);
        unit = NULL;
        assert(ark_link_load_kro(path, &unit) == ARK_LINK_ERR_FORMAT);
        assert(!unit);
    }
}

static void check_session_defaults_and_entry(const char* directory) {
    char kro_path[1024];
    char out_path[1024];
    assert(snprintf(kro_path, sizeof(kro_path), "%s/start.kro", directory) < (int)sizeof(kro_path));
    build_kro_file(kro_path, 0x8664u, "_start", 1, 1, 1, 0, 1, 0);
    assert(snprintf(out_path, sizeof(out_path), "%s/start.elf", directory) < (int)sizeof(out_path));
    ArkLinkSession* session = arklink_session_create();
    assert(session);
    assert(arklink_session_set_target(session, ARK_LINK_TARGET_ELF) == ARK_LINK_OK);
    assert(arklink_session_set_output(session, out_path) == ARK_LINK_OK);
    assert(arklink_session_add_input(session, kro_path) == ARK_LINK_OK);
    assert(arklink_session_link(session) == ARK_LINK_OK);
    arklink_session_destroy(session);
    FILE* file = fopen(out_path, "rb");
    assert(file);
    uint8_t header[64] = {0};
    assert(fread(header, 1, sizeof(header), file) == sizeof(header));
    fclose(file);
    uint64_t entry = 0;
    memcpy(&entry, header + 24, 8);
    assert(entry == 0x401000);

    assert(snprintf(out_path, sizeof(out_path), "%s/start.exe", directory) < (int)sizeof(out_path));
    session = arklink_session_create();
    assert(session);
    assert(arklink_session_set_target(session, ARK_LINK_TARGET_PE) == ARK_LINK_OK);
    assert(arklink_session_set_output(session, out_path) == ARK_LINK_OK);
    assert(arklink_session_add_input(session, kro_path) == ARK_LINK_OK);
    assert(arklink_session_link(session) == ARK_LINK_OK);
    arklink_session_destroy(session);
    file = fopen(out_path, "rb");
    assert(file);
    uint8_t pe_header[512] = {0};
    assert(fread(pe_header, 1, sizeof(pe_header), file) == sizeof(pe_header));
    fclose(file);
    assert(pe_header[0] == 'M' && pe_header[1] == 'Z');
    uint32_t pe_offset = 0;
    memcpy(&pe_offset, pe_header + 60, 4);
    assert(pe_offset + 24 + 24 + 8 <= sizeof(pe_header));
    uint64_t image_base = 0;
    memcpy(&image_base, pe_header + pe_offset + 24 + 24, 8);
    assert(image_base == 0x140000000ull);

    assert(snprintf(kro_path, sizeof(kro_path), "%s/noentry.kro", directory) < (int)sizeof(kro_path));
    build_kro_empty(kro_path, 0x8664u);
    assert(snprintf(out_path, sizeof(out_path), "%s/noentry.elf", directory) < (int)sizeof(out_path));
    session = arklink_session_create();
    assert(session);
    assert(arklink_session_set_target(session, ARK_LINK_TARGET_ELF) == ARK_LINK_OK);
    assert(arklink_session_set_output(session, out_path) == ARK_LINK_OK);
    assert(arklink_session_add_input(session, kro_path) == ARK_LINK_OK);
    assert(arklink_session_link(session) == ARK_LINK_ERR_NOT_FOUND);
    arklink_session_destroy(session);

    assert(snprintf(out_path, sizeof(out_path), "%s/noentry.so", directory) < (int)sizeof(out_path));
    session = arklink_session_create();
    assert(session);
    assert(arklink_session_set_target(session, ARK_LINK_TARGET_ELF) == ARK_LINK_OK);
    assert(arklink_session_set_output_kind(session, ARK_LINK_OUTPUT_SHARED_LIBRARY) == ARK_LINK_OK);
    assert(arklink_session_set_output(session, out_path) == ARK_LINK_OK);
    assert(arklink_session_add_input(session, kro_path) == ARK_LINK_OK);
    assert(arklink_session_link(session) == ARK_LINK_OK);
    arklink_session_destroy(session);
    file = fopen(out_path, "rb");
    assert(file);
    assert(fread(header, 1, sizeof(header), file) == sizeof(header));
    fclose(file);
    uint16_t e_type = 0;
    memcpy(&e_type, header + 16, 2);
    assert(e_type == 3);
}

static void check_section_names(void) {
    char long_name[130];
    memset(long_name, 'a', sizeof(long_name));
    long_name[127] = '\0';
    ArkLinkUnit* unit = ark_link_unit_create("unit");
    assert(unit);
    uint8_t* data = calloc(1, 4);
    assert(data);
    ArkSectionDesc desc = {.name = long_name, .data = data, .size = 4, .alignment = 1};
    ArkLinkSection* sec = ark_link_unit_add_section(unit, &desc);
    assert(sec && strcmp(sec->name, long_name) == 0);
    long_name[127] = 'a';
    long_name[128] = '\0';
    desc.name = long_name;
    assert(ark_link_unit_add_section(unit, &desc) == NULL);
    assert(unit->section_count == 1);
    ark_link_unit_destroy(unit);
    uint8_t local[4] = {0};
    sec = ark_link_section_create(long_name, local, sizeof(local));
    assert(sec == NULL);
    long_name[127] = '\0';
    sec = ark_link_section_create(long_name, local, sizeof(local));
    assert(sec && strcmp(sec->name, long_name) == 0);
    free(sec);
}

int main(int argc, char** argv) {
    assert(argc == 2);
    check_buffer_and_relocations();
    check_layout_defaults_and_unknown();
    check_input_validation();
    check_pe_imports_absolute_and_coalesce();
    check_elf_absolute_and_discarded(argv[1]);
    check_coff_absolute_and_mixed_arch(argv[1]);
    check_kro_validation(argv[1]);
    check_session_defaults_and_entry(argv[1]);
    check_section_names();
    puts("ArkLink W2 regression checks passed");
    return 0;
}
