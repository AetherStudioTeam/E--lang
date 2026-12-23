#include "ArkLink/BackendElf.h"
#include "ArkLink/Loader.h"
#include "../Core/NameIndexMap.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#pragma pack(push, 1)

typedef struct {
    uint8_t e_ident[16];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint64_t e_entry;
    uint64_t e_phoff;
    uint64_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
} Elf64_Ehdr;

typedef struct {
    uint32_t p_type;
    uint32_t p_flags;
    uint64_t p_offset;
    uint64_t p_vaddr;
    uint64_t p_paddr;
    uint64_t p_filesz;
    uint64_t p_memsz;
    uint64_t p_align;
} Elf64_Phdr;

typedef struct {
    uint32_t sh_name;
    uint32_t sh_type;
    uint64_t sh_flags;
    uint64_t sh_addr;
    uint64_t sh_offset;
    uint64_t sh_size;
    uint32_t sh_link;
    uint32_t sh_info;
    uint64_t sh_addralign;
    uint64_t sh_entsize;
} Elf64_Shdr;

typedef struct {
    uint32_t st_name;
    uint8_t st_info;
    uint8_t st_other;
    uint16_t st_shndx;
    uint64_t st_value;
    uint64_t st_size;
} Elf64_Sym;

typedef struct {
    uint64_t r_offset;
    uint64_t r_info;
    int64_t r_addend;
} Elf64_Rela;

#pragma pack(pop)

#define ELFCLASS64 2
#define ELFDATA2LSB 1
#define EV_CURRENT 1
#define ELFOSABI_NONE 0
#define ET_EXEC 2
#define EM_X86_64 0x3E
#define EM_AARCH64 0xB7
#define KRO_ARCH_ARM64 0xAA64u

#define PT_LOAD 1
#define PT_PHDR 6
#define PT_TLS 7
#define PT_GNU_STACK 0x6474e551
#define PF_X 1
#define PF_W 2
#define PF_R 4

#define SHT_NULL 0
#define SHT_PROGBITS 1
#define SHT_SYMTAB 2
#define SHT_STRTAB 3
#define SHT_RELA 4
#define SHT_NOBITS 8
#define SHT_TLS 17

#define SHF_WRITE 0x1
#define SHF_ALLOC 0x2
#define SHF_EXECINSTR 0x4
#define SHF_TLS 0x400

#define STB_LOCAL 0
#define STB_GLOBAL 1
#define STB_WEAK 2
#define STT_NOTYPE 0
#define STT_OBJECT 1
#define STT_FUNC 2
#define STT_SECTION 3
#define STT_FILE 4

#define SHN_UNDEF 0
#define SHN_ABS 0xfff1

#define R_X86_64_64 1
#define R_X86_64_PC32 2
#define R_X86_64_32 10
#define R_X86_64_GOTPC32 29

#define R_AARCH64_ABS64 257
#define R_AARCH64_ABS32 258
#define R_AARCH64_ADR_PREL_PG_HI21 275
#define R_AARCH64_ADD_ABS_LO12_NC 277
#define R_AARCH64_LDR_ABS_LO12_NC 278
#define R_AARCH64_CALL26 283

#define ELF_ST_BIND(i) ((uint8_t)((i) >> 4))
#define ELF_ST_TYPE(i) ((uint8_t)((i) & 0xf))
#define ELF_ST_INFO(b, t) ((uint8_t)(((b) << 4) | ((t) & 0xf)))
#define ELF_R_SYM(i) ((uint32_t)((i) >> 32))
#define ELF_R_TYPE(i) ((uint32_t)((i) & 0xffffffff))
#define ELF_R_INFO(s, t) (((uint64_t)(s) << 32) | (uint64_t)(t))

typedef struct {
    ArkBuffer* buffer;
} ElfStrBuilder;

static int sb_init(ElfStrBuilder* sb) {
    sb->buffer = ark_buffer_create(64, 0);
    if (!sb->buffer) {
        return 0;
    }
    sb->buffer->data[0] = 0;
    sb->buffer->size = 1;
    return 1;
}

static void sb_free(ElfStrBuilder* sb) {
    if (sb && sb->buffer) {
        ark_buffer_destroy(sb->buffer);
        sb->buffer = NULL;
    }
}

static uint32_t sb_add(ElfStrBuilder* sb, const char* s) {
    if (!sb || !sb->buffer) {
        return (uint32_t)-1;
    }
    return ark_buffer_add_string(sb->buffer, s);
}

static int is_tls_kind(ArkSectionKind kind);

static const char* kind_to_canonical(ArkSectionKind kind) {
    switch (kind) {
    case ARK_SECTION_CODE:
        return ".text";
    case ARK_SECTION_DATA:
        return ".data";
    case ARK_SECTION_RODATA:
        return ".rodata";
    case ARK_SECTION_BSS:
        return ".bss";
    case ARK_SECTION_TDATA:
        return ".tdata";
    case ARK_SECTION_TBSS:
        return ".tbss";
    default:
        return ".data";
    }
}

static uint32_t kind_to_sh_type(ArkSectionKind kind) {
    /* All non-BSS sections are PROGBITS here; BSS is chosen by the caller. */
    (void)kind;
    return SHT_PROGBITS;
}

static uint64_t kind_to_sh_flags(ArkSectionKind kind, uint32_t input_flags) {
    uint64_t f = SHF_ALLOC;
    if (kind == ARK_SECTION_CODE) {
        f |= SHF_EXECINSTR;
    }
    if (kind == ARK_SECTION_BSS) {
        f |= SHF_WRITE;
    }
    if (kind == ARK_SECTION_DATA) {
        f |= SHF_WRITE;
    }
    if (is_tls_kind(kind)) {
        f |= SHF_WRITE | SHF_TLS;
    }
    if (input_flags & ARK_SECTION_EXEC) {
        f |= SHF_EXECINSTR;
    }
    if (input_flags & ARK_SECTION_WRITE) {
        f |= SHF_WRITE;
    }
    return f;
}

static int is_bss_kind(ArkSectionKind kind) {
    return kind == ARK_SECTION_BSS || kind == ARK_SECTION_TBSS;
}

static int is_tls_kind(ArkSectionKind kind) {
    return kind == ARK_SECTION_TDATA || kind == ARK_SECTION_TBSS;
}

static uint32_t get_unique_name(ElfStrBuilder* shstrtab, ArkSectionKind kind, size_t occurrence) {
    char buf[64];
    if (occurrence == 0) {
        return sb_add(shstrtab, kind_to_canonical(kind));
    }
    int n = snprintf(buf, sizeof(buf), "%s.%zu", kind_to_canonical(kind), occurrence);
    if (n < 0 || (size_t)n >= sizeof(buf)) {
        return (uint32_t)-1;
    }
    return sb_add(shstrtab, buf);
}

static uint32_t get_rela_name(ElfStrBuilder* shstrtab, const char* target_name) {
    char buf[80];
    int n = snprintf(buf, sizeof(buf), ".rela%s", target_name);
    if (n < 0 || (size_t)n >= sizeof(buf)) {
        return (uint32_t)-1;
    }
    return sb_add(shstrtab, buf);
}

static int reloc_filter_by_section(const ArkResolverReloc* reloc, void* user_data) {
    uint32_t target_sec_idx = *(const uint32_t*)user_data;
    return reloc->section_index == target_sec_idx;
}

typedef struct {
    uint64_t vaddr;
    uint64_t offset;
    uint64_t size;
} ElfMetaSection;

/* Owns temporary linking resources until elf_publish transfers the image. */
typedef struct {
    ArkBackendInput* input;
    ArkImageLayout* layout;
    ElfMetaSection* meta_secs;
    Elf64_Sym* symtab;
    uint32_t* sec_name_off;
    size_t* relocs_per_sec;
    Elf64_Rela** rela_arrays;
    uint8_t* out_buf;
    Elf64_Shdr* shdrs;
    uint64_t page_size;
    uint64_t image_base;
    uint64_t file_size;
    uint64_t shdr_offset;
    uint64_t tls_offset;
    uint64_t tls_vaddr;
    uint64_t tls_filesz;
    uint64_t tls_memsz;
    uint64_t tls_align;
    size_t ns;
    size_t rela_sections;
    size_t elf_shnum;
    size_t rela_shidx_base;
    size_t symtab_shidx;
    size_t strtab_shidx;
    size_t shstrtab_shidx;
    size_t rela_idx;
    size_t next_sym_idx;
    size_t total_syms;
    size_t phdr_load_count;
    int has_tls;
    int n_static_loads;
    NameIndexMap sym_map;
    NameIndexMap sym_map2;
    NameIndexMap name_off_map;
    ElfStrBuilder strtab;
    ElfStrBuilder shstrtab;
    Elf64_Phdr static_loads[48];
} ElfLinkState;

static uint64_t elf_section_vaddr(ElfLinkState* state, size_t index) {
    const ArkSectionLayout* section = ark_layout_get_section(state->layout, index);
    if (!section) {
        fprintf(stderr, "[KrtError] section %zu has no layout\n", index);
        return 0;
    }
    return section->virtual_address;
}

static uint64_t elf_section_offset(ElfLinkState* state, size_t index) {
    const ArkSectionLayout* section = ark_layout_get_section(state->layout, index);
    if (!section) {
        fprintf(stderr, "[KrtError] section %zu has no layout\n", index);
        return 0;
    }
    return section->file_offset;
}

static uint64_t elf_section_vsize(ElfLinkState* state, size_t index) {
    const ArkSectionLayout* section = ark_layout_get_section(state->layout, index);
    if (!section) {
        fprintf(stderr, "[KrtError] section %zu has no layout\n", index);
        return 0;
    }
    return section->virtual_size;
}
static uint64_t elf_meta_vaddr(ElfLinkState* state, size_t index) {
    return state->meta_secs ? state->meta_secs[index].vaddr : 0;
}

static uint64_t elf_meta_offset(ElfLinkState* state, size_t index) {
    return state->meta_secs ? state->meta_secs[index].offset : 0;
}

static uint64_t elf_meta_size(ElfLinkState* state, size_t index) {
    return state->meta_secs ? state->meta_secs[index].size : 0;
}

static void elf_free_relocations(ElfLinkState* state) {
    if (state->rela_arrays) {
        for (size_t i = 0; i < state->rela_sections; i++) {
            free(state->rela_arrays[i]);
        }
        free(state->rela_arrays);
        state->rela_arrays = NULL;
    }
}

static void elf_cleanup(ElfLinkState* state) {
    elf_free_relocations(state);
    free(state->symtab);
    free(state->meta_secs);
    free(state->sec_name_off);
    free(state->relocs_per_sec);
    free(state->out_buf);
    free(state->shdrs);
    sb_free(&state->strtab);
    sb_free(&state->shstrtab);
    nim_free(&state->sym_map);
    nim_free(&state->sym_map2);
    nim_free(&state->name_off_map);
    ark_layout_destroy(state->layout);
}

static int elf_intern_symbol(ElfLinkState* state, const char* name) {
    uint32_t index;
    if (nim_lookup(&state->sym_map, name, &index)) {
        return 1;
    }
    if (sb_add(&state->strtab, name) == UINT32_MAX || !nim_add(&state->sym_map, name, (uint32_t)state->next_sym_idx)) {
        return 0;
    }
    state->next_sym_idx++;
    return 1;
}

static ArkLinkResult elf_prepare(ElfLinkState* state) {
    /* ELF stores section indices and counts in 16 bits; reject oversized inputs
     * up front so every later count/size stays representable. */
    if (state->input->section_count > 65534 || state->input->import_count > (1u << 20) ||
        state->input->export_count > (1u << 20) || state->input->reloc_count > (1u << 24)) {
        return ARK_LINK_ERR_FORMAT;
    }

    state->page_size = 0x1000;
    state->image_base = state->input->image_base ? state->input->image_base : 0x400000;
    state->ns = state->input->section_count;

    state->layout = ark_layout_create(state->input, (uint32_t)state->page_size, (uint32_t)state->page_size);
    if (!state->layout) {
        return ARK_LINK_ERR_MEMORY;
    }
    state->image_base = state->layout->image_base;

    state->relocs_per_sec = (size_t*)calloc(state->ns ? state->ns : 1, sizeof(size_t));
    if (!state->relocs_per_sec) {
        return ARK_LINK_ERR_MEMORY;
    }
    for (size_t i = 0; i < state->input->reloc_count; i++) {
        uint32_t s = state->input->relocs[i].section_index;
        if (s < state->ns) {
            state->relocs_per_sec[s]++;
        }
    }
    state->rela_sections = 0;
    for (size_t i = 0; i < state->ns; i++) {
        if (state->relocs_per_sec[i] > 0) {
            state->rela_sections++;
        }
    }

    if (state->input->import_count > 0) {
        fprintf(stderr, "[KrtError] dynamic imports are not supported for this ELF output\n");
        return ARK_LINK_ERR_UNSUPPORTED;
    }
    state->has_tls = 0;
    for (size_t i = 0; i < state->ns; i++) {
        if (state->input->sections[i].size && is_tls_kind((ArkSectionKind)state->input->sections[i].kind)) {
            state->has_tls = 1;
            break;
        }
    }

    state->elf_shnum = 1 + state->ns + state->rela_sections + 3;
    if (state->elf_shnum > 65535) {
        fprintf(stderr, "[KrtError] ELF section count %zu exceeds 16 bits\n", state->elf_shnum);
        return ARK_LINK_ERR_FORMAT;
    }
    state->rela_shidx_base = 1 + state->ns;
    state->symtab_shidx = state->rela_shidx_base + state->rela_sections;
    state->strtab_shidx = state->symtab_shidx + 1;
    state->shstrtab_shidx = state->strtab_shidx + 1;

    if (!sb_init(&state->shstrtab)) {
        return ARK_LINK_ERR_MEMORY;
    }
    state->sec_name_off = (uint32_t*)calloc(state->elf_shnum, sizeof(uint32_t));
    if (!state->sec_name_off) {
        return ARK_LINK_ERR_MEMORY;
    }
    state->sec_name_off[0] = 0;
    size_t occ[6] = {0, 0, 0, 0, 0, 0};
    for (size_t i = 0; i < state->ns; i++) {
        ArkSectionKind k = (ArkSectionKind)state->input->sections[i].kind;
        size_t kidx = (k == ARK_SECTION_CODE)     ? 0
                      : (k == ARK_SECTION_DATA)   ? 1
                      : (k == ARK_SECTION_RODATA) ? 2
                      : (k == ARK_SECTION_BSS)    ? 3
                      : (k == ARK_SECTION_TDATA)  ? 4
                                                  : 5;
        uint32_t name_off = get_unique_name(&state->shstrtab, k, occ[kidx]++);
        if (name_off == (uint32_t)-1) {
            fprintf(stderr, "[KrtError] failed to append section name %zu\n", i);
            return ARK_LINK_ERR_MEMORY;
        }
        state->sec_name_off[1 + i] = name_off;
    }
    state->rela_idx = 0;
    for (size_t i = 0; i < state->ns; i++) {
        if (state->relocs_per_sec[i] == 0) {
            continue;
        }
        uint32_t name_off = state->sec_name_off[1 + i];
        if (name_off == (uint32_t)-1) {
            fprintf(stderr, "[KrtError] failed to append section name %zu\n", i);
            return ARK_LINK_ERR_MEMORY;
        }
        const char* target_name = (const char*)state->shstrtab.buffer->data + name_off;
        uint32_t rela_off = get_rela_name(&state->shstrtab, target_name);
        if (rela_off == (uint32_t)-1) {
            fprintf(stderr, "[KrtError] failed to append relocation section name %zu\n", i);
            return ARK_LINK_ERR_MEMORY;
        }
        state->sec_name_off[state->rela_shidx_base + state->rela_idx] = rela_off;
        state->rela_idx++;
    }
    state->sec_name_off[state->symtab_shidx] = sb_add(&state->shstrtab, ".symtab");
    state->sec_name_off[state->strtab_shidx] = sb_add(&state->shstrtab, ".strtab");
    state->sec_name_off[state->shstrtab_shidx] = sb_add(&state->shstrtab, ".shstrtab");
    for (size_t i = 1; i < state->elf_shnum; i++) {
        if (state->sec_name_off[i] == (uint32_t)-1) {
            fprintf(stderr, "[KrtError] failed to append section name %zu\n", i);
            return ARK_LINK_ERR_MEMORY;
        }
    }

    if (!sb_init(&state->strtab)) {
        return ARK_LINK_ERR_MEMORY;
    }
    if (sb_add(&state->strtab, "") == UINT32_MAX) {
        return ARK_LINK_ERR_MEMORY;
    }

    state->next_sym_idx = 1 + state->ns;

    for (size_t i = 0; i < state->input->export_count; i++) {
        const char* n = state->input->exports[i].name;
        if (!n) {
            continue;
        }
        if (state->input->exports[i].section_index < state->ns &&
            state->input->exports[i].offset != state->input->exports[i].value) {
            fprintf(stderr, "[KrtError] export '%s' has inconsistent offset/value\n", n);
            return ARK_LINK_ERR_FORMAT;
        }
        if (!elf_intern_symbol(state, n)) {
            return ARK_LINK_ERR_MEMORY;
        }
    }
    for (size_t i = 0; i < state->input->reloc_count; i++) {
        const ArkResolverSymbol* s = state->input->relocs[i].symbol;
        if (!s || !s->name) {
            continue;
        }
        if (!elf_intern_symbol(state, s->name)) {
            return ARK_LINK_ERR_MEMORY;
        }
    }

    state->total_syms = state->next_sym_idx;
    if (state->total_syms > (1u << 25)) {
        fprintf(stderr, "[KrtError] symbol count %zu too large\n", state->total_syms);
        return ARK_LINK_ERR_FORMAT;
    }
    nim_free(&state->sym_map);

    return ARK_LINK_OK;
}

static ArkLinkResult elf_plan_layout(ElfLinkState* state) {
    for (size_t i = 0; i < state->input->reloc_count; i++) {
        ArkResolverReloc* reloc = &state->input->relocs[i];
        if (reloc->symbol && reloc->symbol->section_index < state->ns) {
            uint64_t sec_vaddr =
                ark_layout_get_section(state->layout, reloc->symbol->section_index)
                    ? ark_layout_get_section(state->layout, reloc->symbol->section_index)->virtual_address
                    : 0;
            if (reloc->symbol->value > UINT64_MAX - sec_vaddr) {
                return ARK_LINK_ERR_FORMAT;
            }
            reloc->symbol_address = sec_vaddr + reloc->symbol->value;
            reloc->symbol_address_resolved = 1;
        }
    }

    for (size_t i = 0; i < state->ns; i++) {
        ArkSectionBuffer* target = &state->input->sections[i];
        if (is_bss_kind((ArkSectionKind)target->kind)) {
            continue;
        }
        if (!target->data) {
            if (target->size > 0) {
                fprintf(stderr, "[KrtError] section %zu has size %zu but no data\n", i, target->size);
                return ARK_LINK_ERR_FORMAT;
            }
            continue;
        }

        uint32_t target_sec_idx = (uint32_t)i;
        int reloc_failures = ark_reloc_process_all(state->input->relocs, state->input->reloc_count, ark_reloc_apply_elf,
                                                   reloc_filter_by_section, &target_sec_idx, target->data,
                                                   target->size, state->layout);
        if (reloc_failures != 0) {
            return ARK_LINK_ERR_FORMAT;
        }
    }

    if (state->elf_shnum > 0) {
        state->meta_secs = (ElfMetaSection*)calloc(state->elf_shnum, sizeof(ElfMetaSection));
        if (!state->meta_secs) {
            return ARK_LINK_ERR_MEMORY;
        }
    }

    state->file_size = state->layout->file_size;

    uint64_t cur_offset = state->file_size;

    state->rela_idx = 0;
    for (size_t i = 0; i < state->ns; i++) {
        if (state->relocs_per_sec[i] == 0) {
            continue;
        }
        cur_offset = ark_backend_align_up(cur_offset, sizeof(uint64_t));
        state->meta_secs[state->rela_shidx_base + state->rela_idx].offset = cur_offset;
        state->meta_secs[state->rela_shidx_base + state->rela_idx].vaddr = 0;
        state->meta_secs[state->rela_shidx_base + state->rela_idx].size =
            (uint64_t)(state->relocs_per_sec[i] * sizeof(Elf64_Rela));
        cur_offset += state->meta_secs[state->rela_shidx_base + state->rela_idx].size;
        state->rela_idx++;
    }

    cur_offset = ark_backend_align_up(cur_offset, sizeof(uint64_t));
    state->meta_secs[state->symtab_shidx].offset = cur_offset;
    state->meta_secs[state->symtab_shidx].vaddr = 0;
    state->meta_secs[state->symtab_shidx].size = 0;
    cur_offset += (uint64_t)(state->total_syms * sizeof(Elf64_Sym));

    cur_offset = ark_backend_align_up(cur_offset, 1);
    state->meta_secs[state->strtab_shidx].offset = cur_offset;
    state->meta_secs[state->strtab_shidx].vaddr = 0;
    state->meta_secs[state->strtab_shidx].size = 0;
    cur_offset += state->strtab.buffer->size;

    cur_offset = ark_backend_align_up(cur_offset, 1);
    state->meta_secs[state->shstrtab_shidx].offset = cur_offset;
    state->meta_secs[state->shstrtab_shidx].vaddr = 0;
    state->meta_secs[state->shstrtab_shidx].size = state->shstrtab.buffer->size;
    cur_offset += state->shstrtab.buffer->size;

    cur_offset = ark_backend_align_up(cur_offset, sizeof(uint64_t));
    state->shdr_offset = cur_offset;
    uint64_t shdr_size = (uint64_t)(state->elf_shnum * sizeof(Elf64_Shdr));
    cur_offset += shdr_size;

    state->tls_offset = 0;
    state->tls_vaddr = 0;
    state->tls_filesz = 0;
    state->tls_memsz = 0;
    state->tls_align = 1;

    state->file_size = cur_offset;
    if (state->layout->file_size > state->file_size) {
        state->file_size = state->layout->file_size;
    }

    state->n_static_loads = 0;
    state->phdr_load_count = 0;
    /* PT_PHDR describes memory at image_base + e_phoff. Map the reserved
     * header page, normally as part of the first executable segment. */
    state->static_loads[0] = (Elf64_Phdr){
        .p_type = PT_LOAD, .p_flags = PF_R, .p_offset = 0,
        .p_vaddr = state->image_base, .p_paddr = state->image_base,
        .p_filesz = state->layout->headers_size, .p_memsz = state->layout->headers_size,
        .p_align = state->page_size,
    };
    state->n_static_loads = 1;
    /*
     * Sections are laid out grouped by permission class, so their virtual
     * addresses are no longer in input order.  Walk them by address:
     * building the PT_LOADs in input order makes them overlap, and the
     * later mapping silently wins.
     */
    size_t* sec_order = (size_t*)malloc(state->ns * sizeof(size_t));
    if (!sec_order) {
        return ARK_LINK_ERR_MEMORY;
    }
    for (size_t i = 0; i < state->ns; i++) {
        sec_order[i] = i;
    }
    for (size_t i = 1; i < state->ns; i++) {
        size_t key = sec_order[i];
        uint64_t key_va = ark_layout_get_section(state->layout, key)->virtual_address;
        size_t j = i;
        while (j > 0 &&
               ark_layout_get_section(state->layout, sec_order[j - 1])->virtual_address > key_va) {
            sec_order[j] = sec_order[j - 1];
            j--;
        }
        sec_order[j] = key;
    }
    for (size_t oi = 0; oi < state->ns; oi++) {
        size_t i = sec_order[oi];
        ArkSectionKind k = (ArkSectionKind)state->input->sections[i].kind;
        if (k != ARK_SECTION_CODE && k != ARK_SECTION_DATA && k != ARK_SECTION_RODATA && k != ARK_SECTION_BSS &&
            !is_tls_kind(k)) {
            fprintf(stderr, "[KrtError] unsupported section kind %d\n", (int)k);
            free(sec_order);
            return ARK_LINK_ERR_FORMAT;
        }
        const ArkSectionLayout* lsec = ark_layout_get_section(state->layout, i);
        uint64_t va = elf_section_vaddr(state, i);
        uint64_t vsz = elf_section_vsize(state, i);
        uint64_t off = lsec ? lsec->file_offset : state->meta_secs[i + 1].offset;
        uint32_t f = (k == ARK_SECTION_CODE) ? (PF_R | PF_X) : (k == ARK_SECTION_RODATA) ? PF_R : (PF_R | PF_W);
        uint64_t filesz_add = is_bss_kind(k) ? 0 : vsz;
        if (!vsz) continue;
        if (is_tls_kind(k)) {
            /* The TLS template consists of initialized bytes followed by
             * zero-fill. Its base can differ from image_base + offset
             * when regular BSS precedes it. */
            if (!state->tls_memsz) {
                state->tls_vaddr = va;
                state->tls_offset = off;
            }
            if (filesz_add) {
                if (va - state->tls_vaddr != off - state->tls_offset) {
                    free(sec_order);
                    return ARK_LINK_ERR_UNSUPPORTED;
                }
                state->tls_filesz = off - state->tls_offset + filesz_add;
            }
            state->tls_memsz = va - state->tls_vaddr + vsz;
            if (lsec->alignment > state->tls_align) state->tls_align = lsec->alignment;
        }

        /* Span alignment gaps where file offsets and addresses advance
         * together. A larger section alignment or preceding BSS may
         * change that relationship and require a separate mapping. */
        Elf64_Phdr* c = &state->static_loads[state->n_static_loads - 1];
        uint32_t merged_flags = c->p_flags | f;
        int runnable_and_writable = (merged_flags & PF_X) && (merged_flags & PF_W);
        if (!runnable_and_writable && (!filesz_add || va - c->p_vaddr == off - c->p_offset)) {
            c->p_flags = merged_flags;
            if (filesz_add) c->p_filesz = off - c->p_offset + filesz_add;
            c->p_memsz = va - c->p_vaddr + vsz;
            continue;
        }
        if (state->n_static_loads >= 48) {
            fprintf(stderr, "[KrtError] static PT_LOAD count exceeds 48\n");
            free(sec_order);
            return ARK_LINK_ERR_FORMAT;
        }
        Elf64_Phdr* seg = &state->static_loads[state->n_static_loads++];
        memset(seg, 0, sizeof(*seg));
        seg->p_type = PT_LOAD;
        seg->p_flags = f;
        seg->p_offset = off;
        seg->p_vaddr = va;
        seg->p_paddr = va;
        seg->p_filesz = filesz_add;
        seg->p_memsz = vsz;
        seg->p_align = state->page_size;
    }
    free(sec_order);

    return ARK_LINK_OK;
}

static ArkLinkResult elf_build_symbols(ElfLinkState* state) {
    state->symtab = (Elf64_Sym*)calloc(state->total_syms ? state->total_syms : 1, sizeof(Elf64_Sym));
    if (!state->symtab) {
        return ARK_LINK_ERR_MEMORY;
    }
    for (size_t i = 0; i < state->ns; i++) {
        Elf64_Sym* s = &state->symtab[1 + i];
        s->st_info = ELF_ST_INFO(STB_LOCAL, STT_SECTION);
        s->st_other = 0;
        s->st_shndx = (uint16_t)(1 + i);
        s->st_value = elf_section_vaddr(state, i);
        s->st_size = elf_section_vsize(state, i);
    }
    state->next_sym_idx = 1 + state->ns;

    for (size_t i = 0; i < state->input->export_count; i++) {
        const char* n = state->input->exports[i].name;
        if (!n) {
            continue;
        }
        uint32_t idx;
        if (!nim_lookup(&state->sym_map2, n, &idx)) {
            idx = (uint32_t)state->next_sym_idx++;
            Elf64_Sym* s = &state->symtab[idx];
            s->st_info = ELF_ST_INFO(STB_GLOBAL, state->input->exports[i].is_function ? STT_FUNC :
                state->input->exports[i].symbol_type == ARK_SYM_COMMON ? 5 : STT_OBJECT);
            s->st_other = 0;
            if (state->input->exports[i].section_index < state->ns) {
                s->st_shndx = (uint16_t)(1 + state->input->exports[i].section_index);
                s->st_value =
                    elf_section_vaddr(state, state->input->exports[i].section_index) + state->input->exports[i].value;
                s->st_size = state->input->exports[i].size;
            } else {
                s->st_shndx = SHN_ABS;
                s->st_value = state->input->exports[i].value;
                s->st_size = 0;
            }
            if (!nim_add(&state->sym_map2, n, idx)) {
                return ARK_LINK_ERR_MEMORY;
            }
        }
    }
    for (size_t i = 0; i < state->input->reloc_count; i++) {
        const ArkResolverSymbol* ss = state->input->relocs[i].symbol;
        if (!ss || !ss->name) {
            continue;
        }
        uint32_t idx;
        if (!nim_lookup(&state->sym_map2, ss->name, &idx)) {
            idx = (uint32_t)state->next_sym_idx++;
            Elf64_Sym* s = &state->symtab[idx];
            uint8_t bind = (ss->binding == ARK_BIND_WEAK) ? STB_WEAK : STB_GLOBAL;
            uint8_t type = ss->type == ARK_SYM_COMMON ? 5 : STT_NOTYPE;
            s->st_info = ELF_ST_INFO(bind, type);
            s->st_other = (ss->visibility == ARK_VISIBILITY_HIDDEN) ? 2 : 0;
            if (ss->section_index < state->ns) {
                s->st_shndx = (uint16_t)(1 + ss->section_index);
                s->st_value = elf_section_vaddr(state, ss->section_index) + ss->value;
            } else if (ss->defined) {
                s->st_shndx = SHN_ABS;
                s->st_value = ss->value;
            } else {
                s->st_shndx = SHN_UNDEF;
                s->st_value = 0;
            }
            s->st_size = ss->size;
            if (!nim_add(&state->sym_map2, ss->name, idx)) {
                return ARK_LINK_ERR_MEMORY;
            }
        }
    }
    sb_free(&state->strtab);
    if (!sb_init(&state->strtab)) {
        return ARK_LINK_ERR_MEMORY;
    }
    sb_add(&state->strtab, "");

    size_t next_global_idx = (size_t)(1 + state->ns);
    for (size_t i = 0; i < state->input->export_count; i++) {
        const char* n = state->input->exports[i].name;
        if (!n) {
            continue;
        }
        uint32_t lookup;
        if (nim_lookup(&state->name_off_map, n, &lookup)) {
            continue;
        }
        uint32_t off = sb_add(&state->strtab, n);
        if (off == (uint32_t)-1) {
            return ARK_LINK_ERR_MEMORY;
        }

        Elf64_Sym* s = &state->symtab[next_global_idx];
        s->st_name = off;
        uint64_t export_sec_idx = state->input->exports[i].section_index;
        if (export_sec_idx < state->ns) {
            uint64_t sec_vaddr = elf_section_vaddr(state, export_sec_idx);
            s->st_value = sec_vaddr + state->input->exports[i].value;
        } else {
            s->st_value = state->input->exports[i].value;
        }
        s->st_size = state->input->exports[i].size;
        s->st_info = ELF_ST_INFO(STB_GLOBAL, state->input->exports[i].is_function ? STT_FUNC :
            state->input->exports[i].symbol_type == ARK_SYM_COMMON ? 5 : STT_OBJECT);
        s->st_other = 0;
        s->st_shndx = state->input->exports[i].section_index < state->ns
                          ? (uint16_t)(state->input->exports[i].section_index + 1)
                          : SHN_ABS;

        if (!nim_add(&state->name_off_map, n, off)) {
            return ARK_LINK_ERR_MEMORY;
        }
        next_global_idx++;
    }
    for (size_t i = 0; i < state->input->reloc_count; i++) {
        const ArkResolverSymbol* ss = state->input->relocs[i].symbol;
        if (!ss || !ss->name) {
            continue;
        }
        uint32_t lookup;
        if (nim_lookup(&state->name_off_map, ss->name, &lookup)) {
            continue;
        }
        uint32_t off = sb_add(&state->strtab, ss->name);
        if (off == (uint32_t)-1) {
            return ARK_LINK_ERR_MEMORY;
        }
        state->symtab[next_global_idx].st_name = off;
        if (!nim_add(&state->name_off_map, ss->name, off)) {
            return ARK_LINK_ERR_MEMORY;
        }
        next_global_idx++;
    }
    nim_free(&state->name_off_map);
    return ARK_LINK_OK;
}

static ArkLinkResult elf_build_relocations(ElfLinkState* state) {
    state->rela_arrays = (Elf64_Rela**)calloc(state->rela_sections ? state->rela_sections : 1, sizeof(Elf64_Rela*));
    if (!state->rela_arrays) {
        return ARK_LINK_ERR_MEMORY;
    }
    state->rela_idx = 0;
    for (size_t i = 0; i < state->ns; i++) {
        if (state->relocs_per_sec[i] == 0) {
            continue;
        }
        state->rela_arrays[state->rela_idx] = (Elf64_Rela*)calloc(state->relocs_per_sec[i], sizeof(Elf64_Rela));
        if (!state->rela_arrays[state->rela_idx]) {
            return ARK_LINK_ERR_MEMORY;
        }
        size_t cur = 0;
        for (size_t j = 0; j < state->input->reloc_count; j++) {
            const ArkResolverReloc* r = &state->input->relocs[j];
            if (r->section_index != i) {
                continue;
            }
            uint32_t sym_idx = 0;
            if (r->symbol && r->symbol->name) {
                if (!nim_lookup(&state->sym_map2, r->symbol->name, &sym_idx)) {
                    fprintf(stderr, "[KrtError] relocation symbol '%s' not in symtab\n", r->symbol->name);
                    return ARK_LINK_ERR_FORMAT;
                }
            }
            uint32_t r_type = 0;
            switch (r->type) {
            case ARK_RELOC_ABS64:
                r_type = R_X86_64_64;
                break;
            case ARK_RELOC_ADDR32:
            case ARK_RELOC_SECREL32:
                r_type = R_X86_64_32;
                break;
            case ARK_RELOC_PC32:
                r_type = R_X86_64_PC32;
                break;
            case ARK_RELOC_GOTPC32:
                r_type = R_X86_64_GOTPC32;
                break;
            case ARK_RELOC_AARCH64_ADR_PREL_PG_HI21:
                r_type = R_AARCH64_ADR_PREL_PG_HI21;
                break;
            case ARK_RELOC_AARCH64_ADD_ABS_LO12_NC:
                r_type = R_AARCH64_ADD_ABS_LO12_NC;
                break;
            case ARK_RELOC_AARCH64_LDR_ABS_LO12_NC:
                r_type = R_AARCH64_LDR_ABS_LO12_NC;
                break;
            case ARK_RELOC_AARCH64_CALL26:
                r_type = R_AARCH64_CALL26;
                break;
            case ARK_RELOC_AARCH64_ABS32:
                r_type = R_AARCH64_ABS32;
                break;
            default:
                fprintf(stderr, "[KrtError] unsupported ELF relocation type %d\n", (int)r->type);
                return ARK_LINK_ERR_FORMAT;
            }
            if (r->symbol && r->symbol->section_index == 0 && r->symbol->import_module != NULL) {
                fprintf(stderr, "[KrtError] import relocation without dynamic linking\n");
                return ARK_LINK_ERR_FORMAT;
            }
            state->rela_arrays[state->rela_idx][cur].r_offset = elf_section_vaddr(state, r->section_index) + r->offset;
            state->rela_arrays[state->rela_idx][cur].r_info = ELF_R_INFO(sym_idx, r_type);
            state->rela_arrays[state->rela_idx][cur].r_addend = r->addend -
                ((r->type == ARK_RELOC_PC32 || r->type == ARK_RELOC_GOTPC32) ? 4 : 0);
            cur++;
        }
        state->rela_idx++;
    }

    nim_free(&state->sym_map2);

    return ARK_LINK_OK;
}

static ArkLinkResult elf_write_headers(ElfLinkState* state) {
    state->out_buf = (uint8_t*)calloc(1, state->file_size);
    if (!state->out_buf) {
        return ARK_LINK_ERR_MEMORY;
    }

    Elf64_Ehdr ehdr = {0};
    ehdr.e_ident[0] = 0x7f;
    ehdr.e_ident[1] = 'E';
    ehdr.e_ident[2] = 'L';
    ehdr.e_ident[3] = 'F';
    ehdr.e_ident[4] = ELFCLASS64;
    ehdr.e_ident[5] = ELFDATA2LSB;
    ehdr.e_ident[6] = EV_CURRENT;
    ehdr.e_ident[7] = ELFOSABI_NONE;

    ehdr.e_type = ET_EXEC;
    ehdr.e_machine = (state->input->arch == KRO_ARCH_ARM64) ? EM_AARCH64 : EM_X86_64;
    ehdr.e_version = EV_CURRENT;
    if (state->input->entry_section >= state->ns) {
        fprintf(stderr, "[KrtError] entry section %u out of range (%zu sections)\n", state->input->entry_section,
                state->ns);
        return ARK_LINK_ERR_FORMAT;
    }
    ehdr.e_entry = elf_section_vaddr(state, state->input->entry_section) + state->input->entry_offset;
    ehdr.e_phoff = sizeof(Elf64_Ehdr);
    ehdr.e_shoff = state->shdr_offset;
    ehdr.e_flags = 0;
    ehdr.e_ehsize = sizeof(Elf64_Ehdr);
    ehdr.e_phentsize = sizeof(Elf64_Phdr);

    int needs_gnu_stack = 1;

    /* PT_PHDR must come first: some loaders (notably proot) use it to locate
     * the program header table of the tracee. */
    size_t phdr_load_total = 1 + (size_t)state->n_static_loads + (state->has_tls ? 1 : 0) + (needs_gnu_stack ? 1 : 0);
    Elf64_Phdr phdr_phdr = {0};
    phdr_phdr.p_type = PT_PHDR;
    phdr_phdr.p_flags = PF_R;
    phdr_phdr.p_offset = sizeof(Elf64_Ehdr);
    phdr_phdr.p_vaddr = state->image_base + sizeof(Elf64_Ehdr);
    phdr_phdr.p_paddr = phdr_phdr.p_vaddr;
    phdr_phdr.p_filesz = (uint64_t)(phdr_load_total * sizeof(Elf64_Phdr));
    phdr_phdr.p_memsz = phdr_phdr.p_filesz;
    phdr_phdr.p_align = sizeof(uint64_t);
    memcpy(state->out_buf + sizeof(Elf64_Ehdr), &phdr_phdr, sizeof(phdr_phdr));
    state->phdr_load_count = 1;
    ehdr.e_shentsize = sizeof(Elf64_Shdr);
    ehdr.e_shnum = (uint16_t)state->elf_shnum;
    ehdr.e_shstrndx = (uint16_t)state->shstrtab_shidx;
    for (int li = 0; li < state->n_static_loads; li++) {
        memcpy(state->out_buf + sizeof(Elf64_Ehdr) + state->phdr_load_count * sizeof(Elf64_Phdr),
               &state->static_loads[li], sizeof(Elf64_Phdr));
        state->phdr_load_count++;
    }

    ehdr.e_phnum = (uint16_t)phdr_load_total;
    memcpy(state->out_buf, &ehdr, sizeof(ehdr));

    Elf64_Phdr phdr_tls = {0};
    size_t phdr_write_idx = state->phdr_load_count;
    if (state->has_tls) {
        phdr_tls.p_type = PT_TLS;
        phdr_tls.p_offset = state->tls_offset;
        phdr_tls.p_vaddr = state->tls_vaddr;
        phdr_tls.p_paddr = state->tls_vaddr;
        phdr_tls.p_filesz = state->tls_filesz;
        phdr_tls.p_memsz = state->tls_memsz;
        phdr_tls.p_flags = PF_R | PF_W;
        phdr_tls.p_align = state->tls_align;
        memcpy(state->out_buf + sizeof(Elf64_Ehdr) + phdr_write_idx * sizeof(Elf64_Phdr), &phdr_tls, sizeof(phdr_tls));
        phdr_write_idx++;
    }

    if (needs_gnu_stack) {
        Elf64_Phdr phdr_stack = {0};
        phdr_stack.p_type = PT_GNU_STACK;
        phdr_stack.p_flags = PF_R | PF_W; // RW: readable writable, non-executable stack
        phdr_stack.p_offset = 0;
        phdr_stack.p_vaddr = 0;
        phdr_stack.p_paddr = 0;
        phdr_stack.p_filesz = 0;
        phdr_stack.p_memsz = 0;
        phdr_stack.p_align = 16;

        memcpy(state->out_buf + sizeof(Elf64_Ehdr) + phdr_write_idx * sizeof(Elf64_Phdr), &phdr_stack,
               sizeof(phdr_stack));
        phdr_write_idx++;
    }

    if (phdr_write_idx != phdr_load_total) {
        fprintf(stderr, "[KrtError] program header count mismatch (%zu written vs %zu planned)\n", phdr_write_idx,
                phdr_load_total);
        return ARK_LINK_ERR_FORMAT;
    }

    return ARK_LINK_OK;
}

static ArkLinkResult elf_write_contents(ElfLinkState* state) {
    for (size_t i = 0; i < state->ns; i++) {
        if (is_bss_kind((ArkSectionKind)state->input->sections[i].kind)) {
            continue;
        }
        if (state->input->sections[i].data && state->input->sections[i].size > 0) {
            memcpy(state->out_buf + elf_section_offset(state, i), state->input->sections[i].data,
                   state->input->sections[i].size);
        }
    }
    state->rela_idx = 0;
    for (size_t i = 0; i < state->ns; i++) {
        if (state->relocs_per_sec[i] == 0) {
            continue;
        }
        if (state->rela_arrays[state->rela_idx]) {
            memcpy(state->out_buf + elf_meta_offset(state, state->rela_shidx_base + state->rela_idx),
                   state->rela_arrays[state->rela_idx], state->relocs_per_sec[i] * sizeof(Elf64_Rela));
        }
        free(state->rela_arrays[state->rela_idx]);
        state->rela_idx++;
    }
    free(state->rela_arrays);
    state->rela_arrays = NULL;
    memcpy(state->out_buf + elf_meta_offset(state, state->symtab_shidx), state->symtab,
           state->total_syms * sizeof(Elf64_Sym));
    memcpy(state->out_buf + elf_meta_offset(state, state->strtab_shidx), state->strtab.buffer->data,
           state->strtab.buffer->size);
    memcpy(state->out_buf + elf_meta_offset(state, state->shstrtab_shidx), state->shstrtab.buffer->data,
           state->shstrtab.buffer->size);
    return ARK_LINK_OK;
}

static ArkLinkResult elf_write_section_headers(ElfLinkState* state) {
    state->shdrs = (Elf64_Shdr*)calloc(state->elf_shnum, sizeof(Elf64_Shdr));
    if (!state->shdrs) {
        return ARK_LINK_ERR_MEMORY;
    }

    for (size_t i = 0; i < state->ns; i++) {
        Elf64_Shdr* sh = &state->shdrs[1 + i];
        const ArkSectionLayout* sl = ark_layout_get_section(state->layout, i);
        sh->sh_name = state->sec_name_off[1 + i];
        sh->sh_type = is_bss_kind((ArkSectionKind)state->input->sections[i].kind)
                          ? SHT_NOBITS
                          : kind_to_sh_type((ArkSectionKind)state->input->sections[i].kind);
        sh->sh_flags =
            kind_to_sh_flags((ArkSectionKind)state->input->sections[i].kind, state->input->sections[i].flags);
        sh->sh_addr = elf_section_vaddr(state, i);
        sh->sh_offset = elf_section_offset(state, i);
        sh->sh_size = elf_section_vsize(state, i);
        sh->sh_link = 0;
        sh->sh_info = 0;
        sh->sh_addralign = sl ? sl->alignment : state->input->sections[i].alignment;
        sh->sh_entsize = 0;
    }

    state->rela_idx = 0;
    for (size_t i = 0; i < state->ns; i++) {
        if (state->relocs_per_sec[i] == 0) {
            continue;
        }
        Elf64_Shdr* sh = &state->shdrs[state->rela_shidx_base + state->rela_idx];
        sh->sh_name = state->sec_name_off[state->rela_shidx_base + state->rela_idx];
        sh->sh_type = SHT_RELA;
        sh->sh_flags = 0;
        sh->sh_addr = elf_meta_vaddr(state, state->rela_shidx_base + state->rela_idx);
        sh->sh_offset = elf_meta_offset(state, state->rela_shidx_base + state->rela_idx);
        sh->sh_size = elf_meta_size(state, state->rela_shidx_base + state->rela_idx);
        sh->sh_link = (uint32_t)state->symtab_shidx;
        sh->sh_info = (uint32_t)(1 + i);
        sh->sh_addralign = sizeof(uint64_t);
        sh->sh_entsize = sizeof(Elf64_Rela);
        state->rela_idx++;
    }

    {
        Elf64_Shdr* sh = &state->shdrs[state->symtab_shidx];
        sh->sh_name = state->sec_name_off[state->symtab_shidx];
        sh->sh_type = SHT_SYMTAB;
        sh->sh_flags = 0;
        sh->sh_addr = elf_meta_vaddr(state, state->symtab_shidx);
        sh->sh_offset = elf_meta_offset(state, state->symtab_shidx);
        sh->sh_size = (uint64_t)(state->total_syms * sizeof(Elf64_Sym));
        sh->sh_link = (uint32_t)state->strtab_shidx;
        sh->sh_info = (uint32_t)(1 + state->ns);
        sh->sh_addralign = sizeof(uint64_t);
        sh->sh_entsize = sizeof(Elf64_Sym);
    }

    {
        Elf64_Shdr* sh = &state->shdrs[state->strtab_shidx];
        sh->sh_name = state->sec_name_off[state->strtab_shidx];
        sh->sh_type = SHT_STRTAB;
        sh->sh_flags = 0;
        sh->sh_addr = elf_meta_vaddr(state, state->strtab_shidx);
        sh->sh_offset = elf_meta_offset(state, state->strtab_shidx);
        sh->sh_size = state->strtab.buffer->size;
        sh->sh_link = 0;
        sh->sh_info = 0;
        sh->sh_addralign = 1;
        sh->sh_entsize = 0;
    }
    {
        Elf64_Shdr* sh = &state->shdrs[state->shstrtab_shidx];
        sh->sh_name = state->sec_name_off[state->shstrtab_shidx];
        sh->sh_type = SHT_STRTAB;
        sh->sh_flags = 0;
        sh->sh_addr = elf_meta_vaddr(state, state->shstrtab_shidx);
        sh->sh_offset = elf_meta_offset(state, state->shstrtab_shidx);
        sh->sh_size = state->shstrtab.buffer->size;
        sh->sh_link = 0;
        sh->sh_info = 0;
        sh->sh_addralign = 1;
        sh->sh_entsize = 0;
    }
    memcpy(state->out_buf + state->shdr_offset, state->shdrs, state->elf_shnum * sizeof(Elf64_Shdr));

    return ARK_LINK_OK;
}

static ArkLinkResult elf_publish(ElfLinkState* state, ArkBackendOutput* output) {
    if (state->ns > 0) {
        ArkSectionRvaMap* maps = (ArkSectionRvaMap*)calloc(state->ns, sizeof(ArkSectionRvaMap));
        if (!maps) {
            return ARK_LINK_ERR_MEMORY;
        }
        for (size_t i = 0; i < state->ns; i++) {
            uint64_t rva = elf_section_vaddr(state, i) - state->image_base;
            uint64_t vsize = elf_section_vsize(state, i);
            uint64_t offset = elf_section_offset(state, i);
            if (rva > UINT32_MAX || vsize > UINT32_MAX || offset > UINT32_MAX) {
                fprintf(stderr, "[KrtError] section %zu address or size exceeds 32 bits\n", i);
                free(maps);
                return ARK_LINK_ERR_FORMAT;
            }
            maps[i].rva = (uint32_t)rva;
            maps[i].size = (uint32_t)vsize;
            maps[i].file_offset = (uint32_t)offset;
            maps[i].flags = state->input->sections[i].flags;
        }
        output->section_maps = maps;
        output->section_count = state->ns;
    } else {
        output->section_maps = NULL;
        output->section_count = 0;
    }
    output->data = state->out_buf;
    output->size = state->file_size;
    output->image_base = state->image_base;

    state->out_buf = NULL;
    return ARK_LINK_OK;
}

ArkLinkResult ark_backend_elf_link(ArkLinkContext* ctx, ArkBackendInput* input, ArkBackendOutput* output) {
    (void)ctx;
    if (!input || !output) {
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }
    if ((input->section_count > 0 && !input->sections) || (input->reloc_count > 0 && !input->relocs) ||
        (input->import_count > 0 && !input->imports) || (input->export_count > 0 && !input->exports)) {
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }
    if (input->output_type == ARK_OUTPUT_OBJECT && input->import_count > 0) {
        fprintf(stderr, "[KrtError] object output does not support dynamic imports\n");
        return ARK_LINK_ERR_UNSUPPORTED;
    }
    if (ark_backend_should_use_dynamic_elf(input)) {
        return ark_backend_elf_dynamic_link(ctx, input, output);
    }
    memset(output, 0, sizeof(*output));
    ElfLinkState state = {.input = input};
    ArkLinkResult (*const stages[])(ElfLinkState*) = {
        elf_prepare,       elf_plan_layout,    elf_build_symbols,        elf_build_relocations,
        elf_write_headers, elf_write_contents, elf_write_section_headers};
    ArkLinkResult result = ARK_LINK_OK;
    for (size_t i = 0; i < sizeof(stages) / sizeof(stages[0]); i++) {
        result = stages[i](&state);
        if (result != ARK_LINK_OK) {
            break;
        }
    }
    if (result == ARK_LINK_OK) {
        result = elf_publish(&state, output);
    }
    elf_cleanup(&state);
    return result;
}
