/* Regression checks for dynamic ELF architecture validation and loader bounds. */
#include "ArkLink/Backend.h"
#include "ArkLink/ElfFormat.h"
#include "ArkLink/Loader.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void write_file(const char* path, const uint8_t* data, size_t size) {
    FILE* file = fopen(path, "wb");
    assert(file);
    assert(fwrite(data, 1, size, file) == size);
    assert(fclose(file) == 0);
}

static uint16_t read_machine(const uint8_t* data) {
    uint16_t machine = 0;
    memcpy(&machine, data + 18, sizeof(machine));
    return machine;
}

static void check_dynamic_arch(void) {
    uint8_t code[16] = {0};
    ArkSectionBuffer sections[] = {
        {.data = code, .size = sizeof(code), .kind = ARK_SECTION_CODE, .alignment = 16},
    };
    ArkBackendInput input = {
        .sections = sections, .section_count = 1, .output_type = ARK_OUTPUT_SHARED_LIB, .arch = 0xAA64u};
    ArkBackendOutput output = {0};
    assert(ark_backend_elf_dynamic_link(NULL, &input, &output) == ARK_LINK_ERR_UNSUPPORTED);
    assert(!output.data && !output.section_maps && !output.size && !output.section_count);
    input.arch = 0x1234u;
    assert(ark_backend_elf_dynamic_link(NULL, &input, &output) == ARK_LINK_ERR_UNSUPPORTED);
    assert(!output.data && !output.section_maps);
    input.arch = 0;
    assert(ark_backend_elf_dynamic_link(NULL, &input, &output) == ARK_LINK_OK);
    assert(output.data && output.size >= sizeof(Elf64_Ehdr) && read_machine(output.data) == EM_X86_64);
    free(output.data);
    free(output.section_maps);
    output = (ArkBackendOutput){0};
    input.arch = 0x8664u;
    assert(ark_backend_elf_dynamic_link(NULL, &input, &output) == ARK_LINK_OK);
    assert(output.data && read_machine(output.data) == EM_X86_64);
    free(output.data);
    free(output.section_maps);
}

static void check_loader_short_header(const char* directory) {
    char path[1024];
    assert(snprintf(path, sizeof(path), "%s/short-header.elf", directory) < (int)sizeof(path));
    const uint8_t magic[6] = {0x7f, 'E', 'L', 'F', ELFCLASS64, ELFDATA2LSB};
    write_file(path, magic, sizeof(magic));
    ArkLinkUnit* unit = NULL;
    assert(ark_link_load_elf(path, &unit) == ARK_LINK_ERR_FORMAT);
    assert(!unit);
    uint8_t truncated[63] = {0x7f, 'E', 'L', 'F', ELFCLASS64, ELFDATA2LSB};
    write_file(path, truncated, sizeof(truncated));
    assert(ark_link_load_elf(path, &unit) == ARK_LINK_ERR_FORMAT);
    assert(!unit);
}

static void build_elf_image(uint8_t* image, size_t image_size, const char* shstr, size_t shstr_size) {
    const size_t shdr_count = 3;
    const size_t shstr_offset = sizeof(Elf64_Ehdr) + shdr_count * sizeof(Elf64_Shdr);
    assert(shstr_offset + shstr_size == image_size);
    memset(image, 0, image_size);
    Elf64_Ehdr header = {0};
    memcpy(header.e_ident, ELFMAG, SELFMAG);
    header.e_ident[EI_CLASS] = ELFCLASS64;
    header.e_ident[EI_DATA] = ELFDATA2LSB;
    header.e_ident[EI_VERSION] = EV_CURRENT;
    header.e_type = 1; /* ET_REL */
    header.e_machine = EM_X86_64;
    header.e_version = EV_CURRENT;
    header.e_shoff = sizeof(Elf64_Ehdr);
    header.e_ehsize = sizeof(Elf64_Ehdr);
    header.e_shentsize = sizeof(Elf64_Shdr);
    header.e_shnum = shdr_count;
    header.e_shstrndx = 2;
    memcpy(image, &header, sizeof(header));
    Elf64_Shdr text = {0};
    text.sh_name = 0;
    text.sh_type = SHT_PROGBITS;
    memcpy(image + sizeof(Elf64_Ehdr) + sizeof(Elf64_Shdr), &text, sizeof(text));
    Elf64_Shdr shstrtab = {0};
    shstrtab.sh_type = SHT_STRTAB;
    shstrtab.sh_offset = shstr_offset;
    shstrtab.sh_size = shstr_size;
    shstrtab.sh_addralign = 1;
    memcpy(image + sizeof(Elf64_Ehdr) + 2 * sizeof(Elf64_Shdr), &shstrtab, sizeof(shstrtab));
    memcpy(image + shstr_offset, shstr, shstr_size);
}

static void check_loader_unterminated_shstrtab(const char* directory) {
    char path[1024];
    assert(snprintf(path, sizeof(path), "%s/unterminated-shstrtab.elf", directory) < (int)sizeof(path));
    const size_t shstr_offset = sizeof(Elf64_Ehdr) + 3 * sizeof(Elf64_Shdr);
    const char unterminated[] = ".text";
    const size_t unterminated_size = sizeof(unterminated) - 1;
    uint8_t* image = calloc(1, shstr_offset + unterminated_size);
    assert(image);
    build_elf_image(image, shstr_offset + unterminated_size, unterminated, unterminated_size);
    write_file(path, image, shstr_offset + unterminated_size);
    free(image);
    ArkLinkUnit* unit = NULL;
    assert(ark_link_load_elf(path, &unit) == ARK_LINK_OK);
    assert(unit && unit->section_count == 0);
    ark_link_unit_destroy(unit);

    const char terminated[] = ".text";
    const size_t terminated_size = sizeof(terminated);
    image = calloc(1, shstr_offset + terminated_size);
    assert(image);
    build_elf_image(image, shstr_offset + terminated_size, terminated, terminated_size);
    write_file(path, image, shstr_offset + terminated_size);
    free(image);
    unit = NULL;
    assert(ark_link_load_elf(path, &unit) == ARK_LINK_OK);
    assert(unit && unit->section_count == 1);
    assert(strcmp(unit->sections[0].name, ".text") == 0 && unit->sections[0].kind == ARK_SECTION_CODE);
    ark_link_unit_destroy(unit);
}

int main(int argc, char** argv) {
    assert(argc == 2);
    check_dynamic_arch();
    check_loader_short_header(argv[1]);
    check_loader_unterminated_shstrtab(argv[1]);
    puts("dynamic arch and ELF loader bounds checks passed");
    return 0;
}
