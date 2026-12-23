#include "ArkLink/Backend.h"
#include "ArkLink/Loader.h"
#include "ArkLink/ElfFormat.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#define KRO_ARCH_X86_64 0x8664u

/* Dynamic ELF uses eagerly resolved GOT slots. Its layout is fixed before
 * writing metadata; code addresses and relocations never depend on a later
 * dynsym or string-table resize. Shared images have load bias zero. */
typedef struct ElfDynamicSection {
    Elf64_Shdr header;
    const uint8_t* bytes;
} ElfDynamicSection;
typedef struct ElfLocalGot {
    const ArkResolverSymbol* symbol;
} ElfLocalGot;

static int dynamic_string(ArkBuffer* strings, const char* value, uint32_t* offset) {
    if (!value) {
        return 0;
    }
    *offset = ark_buffer_add_string(strings, value);
    return *offset != UINT32_MAX;
}

static size_t dynamic_import_index(const ArkBackendInput* input, const char* symbol) {
    if (!symbol) {
        return SIZE_MAX;
    }
    for (size_t i = 0; i < input->import_count; ++i) {
        if (input->imports[i].symbol && strcmp(input->imports[i].symbol, symbol) == 0) {
            return i;
        }
    }
    return SIZE_MAX;
}

static int dynamic_is_bss(int kind) {
    return kind == ARK_SECTION_BSS || kind == ARK_SECTION_TBSS;
}
static int dynamic_is_writable(const ArkSectionBuffer* section) {
    return (section->flags & ARK_SECTION_WRITE) || section->kind == ARK_SECTION_DATA || dynamic_is_bss(section->kind);
}
static const char* dynamic_section_name(int kind) {
    switch (kind) {
    case ARK_SECTION_CODE:
        return ".text";
    case ARK_SECTION_DATA:
        return ".data";
    case ARK_SECTION_RODATA:
        return ".rodata";
    case ARK_SECTION_BSS:
        return ".bss";
    default:
        return ".section";
    }
}
static int dynamic_place(ElfDynamicSection* section, uint64_t* cursor, uint64_t base, uint64_t alignment, uint64_t size,
                         uint32_t type, uint64_t flags) {
    uint64_t aligned = ark_backend_align_up(*cursor, alignment);
    if (aligned == UINT64_MAX || size > UINT32_MAX || aligned > UINT32_MAX - size) {
        return 0;
    }
    section->header.sh_type = type;
    section->header.sh_flags = flags;
    section->header.sh_offset = aligned;
    section->header.sh_addr = (flags & SHF_ALLOC) ? base + aligned : 0;
    section->header.sh_size = size;
    section->header.sh_addralign = alignment;
    *cursor = aligned + size;
    return 1;
}
static void dynamic_program(Elf64_Phdr* header, uint32_t type, uint32_t flags, uint64_t offset, uint64_t base,
                            uint64_t filesz, uint64_t memsz, uint64_t alignment) {
    header->p_type = type;
    header->p_flags = flags;
    header->p_offset = offset;
    header->p_vaddr = base + offset;
    header->p_paddr = base + offset;
    header->p_filesz = filesz;
    header->p_memsz = memsz;
    header->p_align = alignment;
}

static ArkLinkResult dynamic_validate(const ArkBackendInput* input) {
    if ((input->section_count > 0 && !input->sections) || (input->reloc_count > 0 && !input->relocs) ||
        (input->import_count > 0 && !input->imports) || (input->export_count > 0 && !input->exports)) {
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }
    for (size_t i = 0; i < input->import_count; ++i) {
        if (!input->imports[i].module || !input->imports[i].symbol) {
            return ARK_LINK_ERR_INVALID_ARGUMENT;
        }
    }
    for (size_t i = 0; i < input->export_count; ++i) {
        if (!input->exports[i].name) {
            return ARK_LINK_ERR_INVALID_ARGUMENT;
        }
    }
    for (size_t i = 0; i < input->reloc_count; ++i) {
        if (input->relocs[i].symbol && !input->relocs[i].symbol->name) {
            return ARK_LINK_ERR_INVALID_ARGUMENT;
        }
    }
    for (size_t i = 0; i < input->section_count; ++i) {
        if (!dynamic_is_bss(input->sections[i].kind) && input->sections[i].size > 0 && !input->sections[i].data) {
            return ARK_LINK_ERR_INVALID_ARGUMENT;
        }
    }
    /* Dynamic output emits x86-64 headers, relocations and import thunks. */
    if (input->arch != 0 && input->arch != KRO_ARCH_X86_64) {
        return ARK_LINK_ERR_UNSUPPORTED;
    }
    if (input->section_count > UINT16_MAX - 16 || input->import_count > UINT32_MAX - 1 ||
        input->export_count > UINT32_MAX - input->import_count - 1 ||
        input->reloc_count > (SIZE_MAX - input->import_count - 1) / 2 ||
        input->reloc_count * 2 + input->import_count + 1 > SIZE_MAX / sizeof(Elf64_Rela)) {
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }
    return ARK_LINK_OK;
}

ArkLinkResult ark_backend_elf_dynamic_link(ArkLinkContext* ctx, ArkBackendInput* input, ArkBackendOutput* output) {
    (void)ctx;
    if (!input || !output) {
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }
    ArkLinkResult validation = dynamic_validate(input);
    if (validation != ARK_LINK_OK) {
        return validation;
    }
    memset(output, 0, sizeof(*output));
    const int shared = input->output_type == ARK_OUTPUT_SHARED_LIB;
    const uint64_t base = shared ? 0 : (input->image_base ? input->image_base : 0x400000);
    const size_t n = input->section_count;
    if (!shared && input->entry_section >= n) {
        return ARK_LINK_ERR_FORMAT;
    }
    const size_t thunk = n + 1, interp = n + 2, dynsym = n + 3, dynstr = n + 4, hash = n + 5;
    const size_t rela = n + 6, got = n + 7, dynamic = n + 8, shstr = n + 9, section_count = n + 10;
    const size_t symbol_count = 1 + input->import_count + input->export_count;
    const size_t program_count = shared ? 7 : 8;
    ArkLinkResult status = ARK_LINK_ERR_MEMORY;
    ElfDynamicSection* sections = calloc(section_count, sizeof(*sections));
    Elf64_Sym* symbols = calloc(symbol_count, sizeof(*symbols));
    uint32_t* import_names = calloc(input->import_count ? input->import_count : 1, sizeof(uint32_t));
    uint32_t* module_names = calloc(input->import_count ? input->import_count : 1, sizeof(uint32_t));
    uint32_t* export_names = calloc(input->export_count ? input->export_count : 1, sizeof(uint32_t));
    Elf64_Rela* relocations = calloc(input->reloc_count * 2 + input->import_count + 1, sizeof(*relocations));
    ElfLocalGot* local_got = calloc(input->reloc_count ? input->reloc_count : 1, sizeof(*local_got));
    size_t* relocation_got = calloc(input->reloc_count ? input->reloc_count : 1, sizeof(*relocation_got));
    size_t got_capacity = 1;
    while (got_capacity < input->reloc_count * 2) {
        if (got_capacity > SIZE_MAX / 2) {
            free(local_got);
            free(relocation_got);
            free(relocations);
            free(sections);
            free(symbols);
            free(import_names);
            free(module_names);
            free(export_names);
            return ARK_LINK_ERR_MEMORY;
        }
        got_capacity *= 2;
    }
    size_t* got_lookup = calloc(got_capacity, sizeof(*got_lookup));
    size_t local_got_count = 0;
    uint32_t* hash_bytes = calloc(3 + symbol_count, sizeof(uint32_t));
    ArkBuffer* names = ark_buffer_create(128, 0);
    ArkBuffer* strings = ark_buffer_create(128, 0);
    uint8_t* bytes = NULL;
    if (!sections || !symbols || !import_names || !module_names || !export_names || !relocations || !hash_bytes ||
        !names || !strings || !local_got || !relocation_got || !got_lookup) {
        goto done;
    }
    for (size_t i = 0; i < input->reloc_count; i++) {
        ArkResolverReloc* relocation = &input->relocs[i];
        relocation_got[i] = SIZE_MAX;
        if (relocation->type != ARK_RELOC_GOTPC32 || !relocation->symbol || !relocation->symbol->defined) {
            continue;
        }
        size_t slot = ((uintptr_t)relocation->symbol >> 4) & (got_capacity - 1);
        while (got_lookup[slot] && local_got[got_lookup[slot] - 1].symbol != relocation->symbol) {
            slot = (slot + 1) & (got_capacity - 1);
        }
        if (!got_lookup[slot]) {
            local_got[local_got_count].symbol = relocation->symbol;
            got_lookup[slot] = ++local_got_count;
        }
        relocation_got[i] = got_lookup[slot] - 1;
    }
    if (ark_buffer_append(names, "", 1) == SIZE_MAX || ark_buffer_append(strings, "", 1) == SIZE_MAX) {
        goto done;
    }
    for (size_t i = 0; i < input->import_count; ++i) {
        if (!input->imports[i].module || !input->imports[i].symbol ||
            !dynamic_string(strings, input->imports[i].symbol, &import_names[i]) ||
            !dynamic_string(strings, input->imports[i].module, &module_names[i])) {
            goto done;
        }
    }
    for (size_t i = 0; i < input->export_count; ++i) {
        if (!dynamic_string(strings, input->exports[i].name, &export_names[i])) {
            goto done;
        }
    }
    for (size_t i = 0; i < n; ++i) {
        ArkSectionBuffer* source = &input->sections[i];
        if (source->kind == ARK_SECTION_TDATA || source->kind == ARK_SECTION_TBSS) {
            status = ARK_LINK_ERR_UNSUPPORTED;
            goto done;
        }
        if (!dynamic_string(names, dynamic_section_name(source->kind), &sections[1 + i].header.sh_name)) {
            goto done;
        }
    }
    const char* meta_names[] = {".plt",      ".interp", ".dynsym",  ".dynstr",  ".hash",
                                ".rela.dyn", ".got",    ".dynamic", ".shstrtab"};
    for (size_t i = 0; i < 9; ++i) {
        if (!dynamic_string(names, meta_names[i], &sections[n + 1 + i].header.sh_name)) {
            goto done;
        }
    }

    uint64_t cursor = sizeof(Elf64_Ehdr) + program_count * sizeof(Elf64_Phdr);
    /* RX segment: all executable source contributions and import thunks. */
    for (size_t i = 0; i < n; ++i) {
        ArkSectionBuffer* source = &input->sections[i];
        if (!(source->flags & ARK_SECTION_EXEC) && source->kind != ARK_SECTION_CODE) {
            continue;
        }
        uint64_t alignment = source->alignment ? source->alignment : 16;
        if (!ark_backend_is_power_of_2(alignment) ||
            !dynamic_place(&sections[1 + i], &cursor, base, alignment, source->size, SHT_PROGBITS,
                           SHF_ALLOC | SHF_EXECINSTR)) {
            status = ARK_LINK_ERR_FORMAT;
            goto done;
        }
        sections[1 + i].bytes = source->data;
    }
    if (!dynamic_place(&sections[thunk], &cursor, base, 16, input->import_count * 16, SHT_PROGBITS,
                       SHF_ALLOC | SHF_EXECINSTR)) {
        status = ARK_LINK_ERR_FORMAT;
        goto done;
    }
    const uint64_t rx_end = cursor;
    cursor = ark_backend_align_up(cursor, 4096);
    const uint64_t ro_start = cursor;
    /* R segment contains constant inputs and all read-only dynamic metadata. */
    for (size_t i = 0; i < n; ++i) {
        ArkSectionBuffer* source = &input->sections[i];
        if (sections[1 + i].header.sh_type || dynamic_is_writable(source)) {
            continue;
        }
        uint64_t alignment = source->alignment ? source->alignment : 8;
        if (!ark_backend_is_power_of_2(alignment) ||
            !dynamic_place(&sections[1 + i], &cursor, base, alignment, source->size, SHT_PROGBITS, SHF_ALLOC)) {
            status = ARK_LINK_ERR_FORMAT;
            goto done;
        }
        sections[1 + i].bytes = source->data;
    }
    static const char loader[] = "/lib64/ld-linux-x86-64.so.2";
    if (!dynamic_place(&sections[interp], &cursor, base, 1, shared ? 0 : sizeof(loader), SHT_PROGBITS, SHF_ALLOC) ||
        !dynamic_place(&sections[dynsym], &cursor, base, 8, symbol_count * sizeof(Elf64_Sym), SHT_DYNSYM, SHF_ALLOC) ||
        !dynamic_place(&sections[dynstr], &cursor, base, 1, strings->size, SHT_STRTAB, SHF_ALLOC) ||
        !dynamic_place(&sections[hash], &cursor, base, 4, (3 + symbol_count) * 4, SHT_HASH, SHF_ALLOC) ||
        !dynamic_place(&sections[rela], &cursor, base, 8,
                       (input->reloc_count * 2 + input->import_count + 1) * sizeof(Elf64_Rela), SHT_RELA, SHF_ALLOC)) {
        status = ARK_LINK_ERR_FORMAT;
        goto done;
    }
    const uint64_t ro_end = cursor;
    cursor = ark_backend_align_up(cursor, 4096);
    const uint64_t rw_start = cursor;
    /* Dynamic tags and GOT occupy one RELRO page range; mutable program data
     * starts on the following page so the loader never freezes user globals. */
    if (!dynamic_place(&sections[got], &cursor, base, 8, (input->import_count + local_got_count) * 8, SHT_PROGBITS,
                       SHF_ALLOC | SHF_WRITE) ||
        !dynamic_place(&sections[dynamic], &cursor, base, 8, (16 + input->import_count) * sizeof(Elf64_Dyn),
                       SHT_DYNAMIC, SHF_ALLOC | SHF_WRITE)) {
        status = ARK_LINK_ERR_FORMAT;
        goto done;
    }
    const uint64_t relro_end = cursor;
    cursor = ark_backend_align_up(cursor, 4096);
    for (size_t i = 0; i < n; ++i) {
        ArkSectionBuffer* source = &input->sections[i];
        if (sections[1 + i].header.sh_type || dynamic_is_bss(source->kind)) {
            continue;
        }
        uint64_t alignment = source->alignment ? source->alignment : 8;
        if (!ark_backend_is_power_of_2(alignment) ||
            !dynamic_place(&sections[1 + i], &cursor, base, alignment, source->size, SHT_PROGBITS,
                           SHF_ALLOC | SHF_WRITE)) {
            status = ARK_LINK_ERR_FORMAT;
            goto done;
        }
        sections[1 + i].bytes = source->data;
    }
    const uint64_t rw_file_end = cursor;
    for (size_t i = 0; i < n; ++i) {
        ArkSectionBuffer* source = &input->sections[i];
        if (!dynamic_is_bss(source->kind)) {
            continue;
        }
        uint64_t alignment = source->alignment ? source->alignment : 8;
        if (!ark_backend_is_power_of_2(alignment) || !dynamic_place(&sections[1 + i], &cursor, base, alignment,
                                                                    source->size, SHT_NOBITS, SHF_ALLOC | SHF_WRITE)) {
            status = ARK_LINK_ERR_FORMAT;
            goto done;
        }
        sections[1 + i].header.sh_offset = rw_file_end;
    }
    const uint64_t rw_memory_end = cursor;
    cursor = rw_file_end;
    if (!dynamic_place(&sections[shstr], &cursor, base, 1, names->size, SHT_STRTAB, 0)) {
        status = ARK_LINK_ERR_FORMAT;
        goto done;
    }
    const uint64_t shoff = ark_backend_align_up(cursor, 8);
    if (shoff > UINT32_MAX - section_count * sizeof(Elf64_Shdr)) {
        status = ARK_LINK_ERR_FORMAT;
        goto done;
    }
    const size_t file_size = (size_t)(shoff + section_count * sizeof(Elf64_Shdr));
    bytes = calloc(1, file_size);
    if (!bytes) {
        goto done;
    }
    for (size_t i = 0; i < n; ++i) {
        if (sections[1 + i].header.sh_type != SHT_NOBITS && sections[1 + i].bytes && sections[1 + i].header.sh_size) {
            memcpy(bytes + sections[1 + i].header.sh_offset, sections[1 + i].bytes,
                   (size_t)sections[1 + i].header.sh_size);
        }
    }
    for (size_t i = 0; i < input->import_count; ++i) {
        symbols[1 + i].st_name = import_names[i];
        symbols[1 + i].st_info = ELF64_ST_INFO(STB_GLOBAL, input->imports[i].is_function ? STT_FUNC : STT_OBJECT);
        uint8_t* stub = bytes + sections[thunk].header.sh_offset + 16 * i;
        uint64_t got_address = sections[got].header.sh_addr + 8 * i;
        int64_t displacement = (int64_t)got_address - (int64_t)(sections[thunk].header.sh_addr + 16 * i + 6);
        if (displacement < INT32_MIN || displacement > INT32_MAX) {
            status = ARK_LINK_ERR_FORMAT;
            goto done;
        }
        int32_t relative = (int32_t)displacement;
        stub[0] = 0xff;
        stub[1] = 0x25;
        memcpy(stub + 2, &relative, 4);
        memset(stub + 6, 0x90, 10);
    }
    size_t relocation_count = 0;
    for (size_t i = 0; i < local_got_count; i++) {
        const ArkResolverSymbol* symbol = local_got[i].symbol;
        if (symbol->section_index >= n) {
            status = ARK_LINK_ERR_FORMAT;
            goto done;
        }
        uint64_t value = sections[1 + symbol->section_index].header.sh_addr + symbol->value;
        uint64_t place = sections[got].header.sh_addr + (input->import_count + i) * 8;
        size_t exported = SIZE_MAX;
        for (size_t j = 0; j < input->export_count; j++) {
            if (input->exports[j].name && symbol->name && strcmp(input->exports[j].name, symbol->name) == 0) {
                exported = j;
                break;
            }
        }
        if (exported != SIZE_MAX) {
            relocations[relocation_count++] =
                (Elf64_Rela){place, ELF64_R_INFO(1 + input->import_count + exported, R_X86_64_GLOB_DAT), 0};
        } else if (shared) {
            relocations[relocation_count++] = (Elf64_Rela){place, ELF64_R_INFO(0, R_X86_64_RELATIVE), (int64_t)value};
        } else {
            memcpy(bytes + sections[got].header.sh_offset + (input->import_count + i) * 8, &value, 8);
        }
    }
    for (size_t i = 0; i < input->export_count; ++i) {
        ArkExportEntry* source = &input->exports[i];
        if (source->section_index >= n || source->offset > sections[1 + source->section_index].header.sh_size) {
            status = ARK_LINK_ERR_FORMAT;
            goto done;
        }
        Elf64_Sym* symbol = &symbols[1 + input->import_count + i];
        symbol->st_name = export_names[i];
        symbol->st_info = ELF64_ST_INFO(STB_GLOBAL, source->is_function                     ? STT_FUNC
                                                    : source->symbol_type == ARK_SYM_COMMON ? STT_COMMON
                                                                                            : STT_OBJECT);
        symbol->st_shndx = (uint16_t)(1 + source->section_index);
        symbol->st_value = sections[1 + source->section_index].header.sh_addr + source->offset;
        symbol->st_size = source->size;
    }
    /* A single bucket is valid and deterministic; all symbols are chained,
     * including data exports. No import-only table can hide local exports. */
    hash_bytes[0] = 1;
    hash_bytes[1] = (uint32_t)symbol_count;
    hash_bytes[2] = symbol_count > 1 ? 1 : 0;
    for (size_t i = 1; i < symbol_count; ++i) {
        hash_bytes[3 + i] = i + 1 < symbol_count ? (uint32_t)(i + 1) : 0;
    }
    for (size_t i = 0; i < input->import_count; ++i) {
        relocations[relocation_count++] =
            (Elf64_Rela){sections[got].header.sh_addr + 8 * i, ELF64_R_INFO(1 + i, R_X86_64_GLOB_DAT), 0};
    }
    int text_relocations = 0;
    for (size_t i = 0; i < input->reloc_count; ++i) {
        ArkResolverReloc* relocation = &input->relocs[i];
        if (relocation->section_index >= n || !relocation->symbol) {
            status = ARK_LINK_ERR_FORMAT;
            goto done;
        }
        Elf64_Shdr* destination = &sections[1 + relocation->section_index].header;
        size_t width = relocation->type == ARK_RELOC_ABS64 ? 8 : 4;
        if (destination->sh_type == SHT_NOBITS || relocation->offset > destination->sh_size ||
            width > destination->sh_size - relocation->offset) {
            status = ARK_LINK_ERR_FORMAT;
            goto done;
        }
        uint8_t* field = bytes + destination->sh_offset + relocation->offset;
        const uint64_t place = destination->sh_addr + relocation->offset;
        uint64_t target = 0;
        size_t imported =
            relocation->symbol->defined ? SIZE_MAX : dynamic_import_index(input, relocation->symbol->name);
        if (imported != SIZE_MAX) {
            if (relocation->type == ARK_RELOC_ABS64) {
                relocations[relocation_count++] =
                    (Elf64_Rela){place, ELF64_R_INFO(1 + imported, R_X86_64_64), relocation->addend};
                text_relocations |= !(destination->sh_flags & SHF_WRITE);
                continue;
            }
            if (relocation->type == ARK_RELOC_GOTPC32) {
                target = sections[got].header.sh_addr + 8 * imported;
            } else if (relocation->type == ARK_RELOC_PC32 && input->imports[imported].is_function) {
                target = sections[thunk].header.sh_addr + 16 * imported;
            } else {
                status = ARK_LINK_ERR_UNSUPPORTED;
                goto done;
            }
        } else if (relocation->symbol->defined && relocation->symbol->section_index < n) {
            target = relocation->type == ARK_RELOC_GOTPC32
                         ? sections[got].header.sh_addr + (input->import_count + relocation_got[i]) * 8
                         : sections[1 + relocation->symbol->section_index].header.sh_addr + relocation->symbol->value;
        } else {
            status = ARK_LINK_ERR_UNRESOLVED_SYMBOL;
            goto done;
        }
        if (relocation->type == ARK_RELOC_ABS64) {
            uint64_t value = target + relocation->addend;
            memcpy(field, &value, 8);
            if (shared) {
                relocations[relocation_count++] =
                    (Elf64_Rela){place, ELF64_R_INFO(0, R_X86_64_RELATIVE), (int64_t)value};
                text_relocations |= !(destination->sh_flags & SHF_WRITE);
            }
        } else if (relocation->type == ARK_RELOC_PC32 || relocation->type == ARK_RELOC_GOTPC32) {
            int64_t value = (int64_t)(target + relocation->addend) - (int64_t)(place + 4);
            if (value < INT32_MIN || value > INT32_MAX) {
                status = ARK_LINK_ERR_FORMAT;
                goto done;
            }
            int32_t bounded = (int32_t)value;
            memcpy(field, &bounded, 4);
        } else if (relocation->type == ARK_RELOC_ADDR32 || relocation->type == ARK_RELOC_SECREL32) {
            if (shared) {
                status = ARK_LINK_ERR_UNSUPPORTED;
                goto done;
            }
            uint64_t value = target + relocation->addend;
            if (value > UINT32_MAX) {
                status = ARK_LINK_ERR_FORMAT;
                goto done;
            }
            uint32_t bounded = (uint32_t)value;
            memcpy(field, &bounded, 4);
        } else {
            status = ARK_LINK_ERR_UNSUPPORTED;
            goto done;
        }
    }
    sections[rela].header.sh_size = relocation_count * sizeof(Elf64_Rela);
    sections[dynsym].header.sh_link = (uint32_t)dynstr;
    sections[dynsym].header.sh_info = 1;
    sections[dynsym].header.sh_entsize = sizeof(Elf64_Sym);
    sections[hash].header.sh_link = (uint32_t)dynsym;
    sections[rela].header.sh_link = (uint32_t)dynsym;
    sections[rela].header.sh_entsize = sizeof(Elf64_Rela);
    sections[dynamic].header.sh_link = (uint32_t)dynstr;
    sections[dynamic].header.sh_entsize = sizeof(Elf64_Dyn);
    memcpy(bytes + sections[dynsym].header.sh_offset, symbols, symbol_count * sizeof(Elf64_Sym));
    memcpy(bytes + sections[dynstr].header.sh_offset, strings->data, strings->size);
    memcpy(bytes + sections[hash].header.sh_offset, hash_bytes, (3 + symbol_count) * 4);
    memcpy(bytes + sections[rela].header.sh_offset, relocations, relocation_count * sizeof(Elf64_Rela));
    memcpy(bytes + sections[shstr].header.sh_offset, names->data, names->size);
    if (!shared) {
        memcpy(bytes + sections[interp].header.sh_offset, loader, sizeof(loader));
    }
    Elf64_Dyn* tags = (Elf64_Dyn*)(bytes + sections[dynamic].header.sh_offset);
    size_t tag_count = 0;
#define TAG(kind, value)                                                                                               \
    do {                                                                                                               \
        tags[tag_count].d_tag = (kind);                                                                                \
        tags[tag_count++].d_un.d_val = (value);                                                                        \
    } while (0)
    TAG(DT_STRTAB, sections[dynstr].header.sh_addr);
    TAG(DT_STRSZ, strings->size);
    TAG(DT_SYMTAB, sections[dynsym].header.sh_addr);
    TAG(DT_SYMENT, sizeof(Elf64_Sym));
    TAG(DT_HASH, sections[hash].header.sh_addr);
    TAG(DT_RELA, sections[rela].header.sh_addr);
    TAG(DT_RELASZ, relocation_count * sizeof(Elf64_Rela));
    TAG(DT_RELAENT, sizeof(Elf64_Rela));
    TAG(DT_BIND_NOW, 0);
    TAG(DT_FLAGS, DF_BIND_NOW | (text_relocations ? DF_TEXTREL : 0));
    for (size_t i = 0; i < input->import_count; ++i) {
        int seen = 0;
        for (size_t j = 0; j < i; ++j) {
            if (strcmp(input->imports[i].module, input->imports[j].module) == 0) {
                seen = 1;
                break;
            }
        }
        if (!seen) {
            TAG(DT_NEEDED, module_names[i]);
        }
    }
    if (text_relocations) {
        TAG(DT_TEXTREL, 0);
    }
    TAG(DT_NULL, 0);
#undef TAG
    sections[dynamic].header.sh_size = tag_count * sizeof(Elf64_Dyn);
    Elf64_Ehdr* header = (Elf64_Ehdr*)bytes;
    memcpy(header->e_ident, ELFMAG, SELFMAG);
    header->e_ident[EI_CLASS] = ELFCLASS64;
    header->e_ident[EI_DATA] = ELFDATA2LSB;
    header->e_ident[EI_VERSION] = EV_CURRENT;
    header->e_type = shared ? ET_DYN : ET_EXEC;
    header->e_machine = EM_X86_64;
    header->e_version = EV_CURRENT;
    header->e_ehsize = sizeof(*header);
    header->e_phoff = sizeof(*header);
    header->e_phentsize = sizeof(Elf64_Phdr);
    header->e_phnum = (uint16_t)program_count;
    header->e_shoff = shoff;
    header->e_shentsize = sizeof(Elf64_Shdr);
    header->e_shnum = (uint16_t)section_count;
    header->e_shstrndx = (uint16_t)shstr;
    if (input->entry_section < n) {
        header->e_entry = sections[1 + input->entry_section].header.sh_addr + input->entry_offset;
    }
    Elf64_Phdr* programs = (Elf64_Phdr*)(bytes + header->e_phoff);
    dynamic_program(&programs[0], PT_PHDR, PF_R, sizeof(Elf64_Ehdr), base, program_count * sizeof(Elf64_Phdr),
                    program_count * sizeof(Elf64_Phdr), 8);
    dynamic_program(&programs[1], PT_LOAD, PF_R | PF_X, 0, base, rx_end, rx_end, 4096);
    dynamic_program(&programs[2], PT_LOAD, PF_R, ro_start, base, ro_end - ro_start, ro_end - ro_start, 4096);
    dynamic_program(&programs[3], PT_LOAD, PF_R | PF_W, rw_start, base, rw_file_end - rw_start,
                    rw_memory_end - rw_start, 4096);
    dynamic_program(&programs[4], PT_DYNAMIC, PF_R | PF_W, sections[dynamic].header.sh_offset, base,
                    sections[dynamic].header.sh_size, sections[dynamic].header.sh_size, 8);
    dynamic_program(&programs[5], PT_GNU_STACK, PF_R | PF_W, 0, 0, 0, 0, 16);
    dynamic_program(&programs[6], PT_GNU_RELRO, PF_R, rw_start, base, relro_end - rw_start, relro_end - rw_start, 1);
    if (!shared) {
        dynamic_program(&programs[7], PT_INTERP, PF_R, sections[interp].header.sh_offset, base, sizeof(loader),
                        sizeof(loader), 1);
    }
    for (size_t i = 0; i < section_count; ++i) {
        memcpy(bytes + shoff + i * sizeof(Elf64_Shdr), &sections[i].header, sizeof(Elf64_Shdr));
    }
    output->section_maps = calloc(n ? n : 1, sizeof(*output->section_maps));
    if (!output->section_maps) {
        goto done;
    }
    for (size_t i = 0; i < n; ++i) {
        Elf64_Shdr* section = &sections[1 + i].header;
        output->section_maps[i] = (ArkSectionRvaMap){(uint32_t)(section->sh_addr - base), (uint32_t)section->sh_size,
                                                     (uint32_t)section->sh_offset, input->sections[i].flags};
    }
    output->data = bytes;
    bytes = NULL;
    output->size = file_size;
    output->image_base = base;
    output->section_count = n;
    status = ARK_LINK_OK;
done:
    free(bytes);
    free(sections);
    free(symbols);
    free(import_names);
    free(module_names);
    free(export_names);
    free(relocations);
    free(hash_bytes);
    ark_buffer_destroy(names);
    ark_buffer_destroy(strings);
    free(local_got);
    free(relocation_got);
    free(got_lookup);
    return status;
}
