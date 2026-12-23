/* Exercise file-format helpers and validate their serialized output directly. */
#include "../../ArkLink/src/Backend/BackendPe.c"
#include "ArkLink/Loader.h"
#include "Tools/KroWriter.h"
#include <assert.h>

static void check_buffer(void) {
    assert(ark_backend_align_up(17, 16) == 32);
    assert(ark_backend_align_up(17, 3) == 18);
    assert(ark_backend_align_up(18, 3) == 18);
    assert(ark_backend_align_up(UINT64_MAX - 2, 8) == UINT64_MAX);
    uint32_t aligned = 0;
    assert(ark_backend_align_up_32(UINT32_MAX - 2, 8, &aligned) != 0);
    assert(ark_backend_align_up_32(17, 8, &aligned) == 0 && aligned == 24);
    assert(ark_backend_align_up(UINT64_MAX, 1) == UINT64_MAX);
    ArkBuffer* buffer = ark_buffer_create(4, 0x1000);
    assert(buffer);
    assert(ark_buffer_append(buffer, "abcd", 4) == 0);
    assert(ark_buffer_append(buffer, buffer->data, 4) == 4);
    assert(buffer->size == 8 && !memcmp(buffer->data, "abcdabcd", 8));
    assert(ark_buffer_append(buffer, buffer->data + 2, 7) == SIZE_MAX);
    assert(ark_buffer_append_zero(buffer, SIZE_MAX) == SIZE_MAX);
    assert(buffer->size == 8);
    assert(ark_buffer_get_rva(buffer, UINT32_MAX) == UINT32_MAX);
    assert(ark_buffer_get_rva(buffer, 8) == 0x1008);
    ark_buffer_align(buffer, 16);
    assert(buffer->size == 16);
    for (size_t i = 8; i < 16; i++) {
        assert(!buffer->data[i]);
    }
    ark_buffer_destroy(buffer);
}

static void check_imports(void) {
    enum { COUNT = 1200, MODULES = 3 };
    const char* modules[MODULES] = {"a.dll", "even.dll", "third.dll"};
    ArkImportEntry* imports = calloc(COUNT, sizeof(*imports));
    char (*names)[192] = calloc(COUNT, sizeof(*names));
    assert(imports && names);
    for (int i = 0; i < COUNT; i++) {
        snprintf(names[i], sizeof(names[i]), "Function_%04d_%0160d", i, i);
        imports[i].module = modules[i % MODULES];
        imports[i].symbol = names[i];
        imports[i].is_function = i % 2;
    }
    ArkBackendInput input = {.imports = imports, .import_count = COUNT};
    size_t size, entries;
    uint32_t iat;
    uint32_t base = 0x2000;
    uint8_t* data = generate_import_table(&input, base, &size, &iat, &entries);
    assert(data && size > 200000 && entries == COUNT + MODULES && iat % 8 == 0);
    size_t cursor = iat - base;
    for (int m = 0; m < MODULES; m++) {
        PE_IMPORT_DIRECTORY_ENTRY directory;
        memcpy(&directory, data + m * sizeof(directory), sizeof(directory));
        assert(!strcmp((char*)data + directory.NameRVA - base, modules[m]));
        assert(directory.ImportLookupTableRVA % 8 == 0);
        assert(directory.ImportAddressTableRVA - base == cursor);
        for (int j = 0; j <= COUNT / MODULES; j++) {
            uint64_t lookup, address;
            memcpy(&lookup, data + directory.ImportLookupTableRVA - base + j * 8, 8);
            memcpy(&address, data + cursor + j * 8, 8);
            assert(lookup == address);
            if (j == COUNT / MODULES) {
                assert(!lookup);
            } else {
                assert(lookup >= base && lookup - base + 2 < size);
                assert(!strcmp((char*)data + lookup - base + 2, names[j * MODULES + m]));
            }
        }
        cursor += (COUNT / MODULES + 1) * 8;
    }
    assert(cursor - (iat - base) == entries * 8);
    free(data);
    free(names);
    free(imports);
}

static void check_kro(const char* filename) {
    KROWriter* writer = kro_writer_create(KRO_ARCH_X86_64);
    assert(writer);
    uint8_t byte = 0xcc;
    kro_write_code(writer, &byte, 1);
    kro_write_data(writer, &byte, 1);
    assert(kro_write_code_aligned(writer, &byte, 1, 256) == 256);
    assert(kro_write_data_aligned(writer, &byte, 1, 32) == 32);

    assert(kro_get_code_offset(writer) == 257);
    kro_set_code_offset(writer, 1);
    kro_write_code(writer, &byte, 1);
    kro_set_code_offset(writer, 257);
    assert(kro_get_code_offset(writer) == 257);
    assert(kro_get_data_offset(writer) == 33);

    assert(kro_reserve_bss(writer, 1, 0));
    assert(kro_reserve_bss(writer, 1, 6));
    assert(!kro_reserve_bss(writer, 1, 32));
    assert(!kro_reserve_bss(writer, UINT32_MAX, 0));
    assert(kro_add_import_symbol(writer, "ExitProcess", "kernel32.dll") == 0);
    assert(kro_add_symbol(writer, "buffer", KRO_SYM_OBJECT, KRO_BIND_GLOBAL, KRO_SEC_BSS, 64) == 1);
    assert(kro_add_undefined_symbol(writer, "external") == 2);
    assert(kro_write_file(writer, filename));
    FILE* file = fopen(filename, "rb");
    assert(file);
    KROHeader header;
    assert(fread(&header, sizeof(header), 1, file) == 1);
    assert(header.bss_align == 64 && header.bss_size == 65);
    assert(fgetc(file) == byte);
    assert(fgetc(file) == byte);
    for (int i = 2; i < 256; i++) {
        assert(fgetc(file) == 0x90);
    }
    assert(fgetc(file) == byte);
    fclose(file);

    ArkLinkUnit* unit = NULL;
    assert(ark_link_load_kro(filename, &unit) == ARK_LINK_OK);
    assert(unit && unit->symbol_count == 3);
    assert(unit->symbols[0].type == ARK_SYM_FUNC && !unit->symbols[0].section_index);
    assert(unit->symbols[0].import_module && !strcmp(unit->symbols[0].import_module, "kernel32.dll"));
    assert(!strcmp(unit->symbols[0].name, "ExitProcess"));
    uint16_t section = unit->symbols[1].section_index;
    assert(section && section <= unit->section_count);
    assert(unit->sections[section - 1].kind == ARK_SECTION_BSS);
    assert(unit->sections[section - 1].alignment == 64 && unit->symbols[1].value == 64);
    assert(!unit->symbols[2].section_index && !unit->symbols[2].import_module);
    ark_link_unit_destroy(unit);

    // Writer errors are sticky. An invalid write must prevent publication.
    assert(kro_write_code(writer, &byte, UINT32_MAX) == 0);
    kro_set_code_offset(writer, UINT32_MAX);
    assert(kro_get_code_offset(writer) == 257);
    assert(!kro_write_file(writer, filename));
    kro_writer_destroy(writer);
}

static void check_writer_symbols(void) {
    KROWriter* writer = kro_writer_create(KRO_ARCH_X86_64);
    assert(writer);
    int first = kro_add_undefined_symbol(writer, "first");
    assert(first == 0 && kro_find_symbol(writer, "missing") == -1);
    char name[128];
    for (int i = 1; i <= 8192; ++i) {
        snprintf(name, sizeof(name), "repeated-prefix-name-%06d", i);
        int ordinal = i % 2 ? kro_add_import_symbol(writer, name, "m.dll")
                            : kro_add_symbol(writer, name, KRO_SYM_FUNC, KRO_BIND_GLOBAL, KRO_SEC_TEXT, i);
        assert(ordinal == i && kro_find_symbol(writer, name) == i);
        assert(kro_find_symbol(writer, "missing") == -1);
    }
    assert(kro_add_import_symbol(writer, "first", "other.dll") == 8193);
    assert(kro_find_symbol(writer, "first") == first);
    for (int i = 8192; i >= 1; --i) {
        snprintf(name, sizeof(name), "repeated-prefix-name-%06d", i);
        assert(kro_find_symbol(writer, name) == i);
    }
    kro_writer_destroy(writer);
}

static void check_writer_error_recording(const char* filename) {
    uint8_t byte = 0xcc;

    KROWriter* writer = kro_writer_create(KRO_ARCH_X86_64);
    assert(writer);
    assert(kro_write_data_aligned(writer, &byte, 1, 3) == 0);
    assert(kro_get_data_offset(writer) == 0);
    assert(!kro_write_file(writer, filename));
    kro_writer_destroy(writer);

    writer = kro_writer_create(KRO_ARCH_X86_64);
    assert(writer);
    assert(kro_write_code_aligned(writer, &byte, 1, 3) == 0);
    assert(kro_get_code_offset(writer) == 0);
    assert(!kro_write_file(writer, filename));
    kro_writer_destroy(writer);

    writer = kro_writer_create(KRO_ARCH_X86_64);
    assert(writer);
    assert(kro_write_data_aligned(writer, NULL, 1, 8) == 0);
    assert(!kro_write_file(writer, filename));
    kro_writer_destroy(writer);

    writer = kro_writer_create(KRO_ARCH_X86_64);
    assert(writer);
    assert(kro_write_code_aligned(writer, &byte, 0, 8) == 0);
    assert(!kro_write_file(writer, filename));
    kro_writer_destroy(writer);

    writer = kro_writer_create(KRO_ARCH_X86_64);
    assert(writer);
    assert(kro_add_undefined_symbol(writer, "target") == 0);
    kro_add_reloc(writer, 99, 0, 0, KRO_RELOC_ABS64, 0);
    assert(!kro_write_file(writer, filename));
    kro_writer_destroy(writer);

    writer = kro_writer_create(KRO_ARCH_X86_64);
    assert(writer);
    assert(kro_add_undefined_symbol(writer, "target") == 0);
    kro_add_reloc(writer, KRO_SEC_TEXT, 0, 1, KRO_RELOC_ABS64, 0);
    assert(!kro_write_file(writer, filename));
    kro_writer_destroy(writer);

    writer = kro_writer_create(KRO_ARCH_X86_64);
    assert(writer);
    assert(kro_add_undefined_symbol(writer, "target") == 0);
    for (int i = 0; i < 20; i++) {
        kro_add_reloc(writer, KRO_SEC_TEXT, (uint32_t)i, 0, KRO_RELOC_PC32, 0);
    }
    assert(kro_write_file(writer, filename));
    FILE* file = fopen(filename, "rb");
    assert(file);
    KROHeader header;
    assert(fread(&header, sizeof(header), 1, file) == 1);
    assert(header.text_reloc_count == 20 && header.total_reloc_count == 20);
    fclose(file);
    kro_writer_destroy(writer);
}

int main(int argc, char** argv) {
    assert(argc == 2);
    check_buffer();
    check_imports();
    check_writer_symbols();
    check_kro(argv[1]);
    check_writer_error_recording(argv[1]);
    puts("buffer reuse, PE import tables and KRO alignment checks passed");
    return 0;
}
