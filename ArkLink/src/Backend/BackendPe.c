#include "ArkLink/BackendPe.h"
#include "ArkLink/Loader.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#pragma pack(push, 1)

typedef struct {
    uint16_t e_magic;
    uint16_t e_cblp;
    uint16_t e_cp;
    uint16_t e_crlc;
    uint16_t e_cparhdr;
    uint16_t e_minalloc;
    uint16_t e_maxalloc;
    uint16_t e_ss;
    uint16_t e_sp;
    uint16_t e_csum;
    uint16_t e_ip;
    uint16_t e_cs;
    uint16_t e_lfarlc;
    uint16_t e_ovno;
    uint16_t e_res[4];
    uint16_t e_oemid;
    uint16_t e_oeminfo;
    uint16_t e_res2[10];
    uint32_t e_lfanew;
} PE_DOS_HEADER;

#define PE_SIGNATURE 0x00004550

typedef struct {
    uint16_t Machine;
    uint16_t NumberOfSections;
    uint32_t TimeDateStamp;
    uint32_t PointerToSymbolTable;
    uint32_t NumberOfSymbols;
    uint16_t SizeOfOptionalHeader;
    uint16_t Characteristics;
} PE_COFF_HEADER;

#define PE_OPT_HDR_MAGIC_PE32 0x10b
#define PE_OPT_HDR_MAGIC_PE32_PLUS 0x20b

typedef struct {
    uint32_t VirtualAddress;
    uint32_t Size;
} PE_DATA_DIRECTORY;

typedef struct {
    uint16_t Magic;
    uint8_t MajorLinkerVersion;
    uint8_t MinorLinkerVersion;
    uint32_t SizeOfCode;
    uint32_t SizeOfInitializedData;
    uint32_t SizeOfUninitializedData;
    uint32_t AddressOfEntryPoint;
    uint32_t BaseOfCode;
    uint64_t ImageBase;
    uint32_t SectionAlignment;
    uint32_t FileAlignment;
    uint16_t MajorOperatingSystemVersion;
    uint16_t MinorOperatingSystemVersion;
    uint16_t MajorImageVersion;
    uint16_t MinorImageVersion;
    uint16_t MajorSubsystemVersion;
    uint16_t MinorSubsystemVersion;
    uint32_t Win32VersionValue;
    uint32_t SizeOfImage;
    uint32_t SizeOfHeaders;
    uint32_t CheckSum;
    uint16_t Subsystem;
    uint16_t DllCharacteristics;
    uint64_t SizeOfStackReserve;
    uint64_t SizeOfStackCommit;
    uint64_t SizeOfHeapReserve;
    uint64_t SizeOfHeapCommit;
    uint32_t LoaderFlags;
    uint32_t NumberOfRvaAndSizes;
    PE_DATA_DIRECTORY DataDirectory[16];
} PE_OPTIONAL_HEADER_64;

typedef struct {
    uint8_t Name[8];
    uint32_t VirtualSize;
    uint32_t VirtualAddress;
    uint32_t SizeOfRawData;
    uint32_t PointerToRawData;
    uint32_t PointerToRelocations;
    uint32_t PointerToLinenumbers;
    uint16_t NumberOfRelocations;
    uint16_t NumberOfLinenumbers;
    uint32_t Characteristics;
} PE_SECTION_HEADER;

#define PE_MACHINE_AMD64 0x8664
#define PE_CHAR_EXECUTABLE_IMAGE 0x0002
#define PE_CHAR_LARGE_ADDRESS_AWARE 0x0020
#define PE_CHAR_DEBUG_STRIPPED 0x0200
#define PE_CHAR_DLL 0x2000
#define PE_SCN_CNT_CODE 0x00000020
#define PE_SCN_CNT_INITIALIZED_DATA 0x00000040
#define PE_SCN_CNT_UNINITIALIZED_DATA 0x00000080
#define PE_SCN_MEM_EXECUTE 0x20000000
#define PE_SCN_MEM_READ 0x40000000
#define PE_SCN_MEM_WRITE 0x80000000
#define PE_SUBSYSTEM_WINDOWS_CUI 3
#define PE_DD_EXPORT 0
#define PE_DD_IMPORT 1
#define PE_DD_RESOURCE 2
#define PE_DD_EXCEPTION 3
#define PE_DD_CERTIFICATE 4
#define PE_DD_BASE_RELOCATION 5
#define PE_DD_DEBUG 6
#define PE_DD_ARCHITECTURE 7
#define PE_DD_GLOBAL_PTR 8
#define PE_DD_TLS 9
#define PE_DD_LOAD_CONFIG 10
#define PE_DD_BOUND_IMPORT 11
#define PE_DD_IAT 12
#define PE_DD_DELAY_IMPORT 13
#define PE_DD_COM_DESCRIPTOR 14
#define PE_REL_BASED_ABS 0
#define PE_REL_BASED_HIGH 1
#define PE_REL_BASED_LOW 2
#define PE_REL_BASED_HIGHLOW 3
#define PE_REL_BASED_HIGHADJ 4
#define PE_REL_BASED_DIR64 10

typedef struct {
    uint32_t ImportLookupTableRVA;
    uint32_t TimeDateStamp;
    uint32_t ForwarderChain;
    uint32_t NameRVA;
    uint32_t ImportAddressTableRVA;
} PE_IMPORT_DIRECTORY_ENTRY;

typedef struct {
    uint64_t Value;
} PE_IMPORT_LOOKUP_ENTRY;

typedef struct {
    uint16_t Hint;
    char Name[1];
} PE_HINT_NAME_ENTRY;

typedef struct {
    uint32_t PageRVA;
    uint32_t BlockSize;

} PE_BASE_RELOCATION_BLOCK;

typedef struct {
    uint32_t ExportFlags;
    uint32_t TimeDateStamp;
    uint16_t MajorVersion;
    uint16_t MinorVersion;
    uint32_t NameRVA;
    uint32_t OrdinalBase;
    uint32_t AddressTableEntries;
    uint32_t NumberOfNamePointers;
    uint32_t ExportAddressTableRVA;
    uint32_t NamePointerRVA;
    uint32_t OrdinalTableRVA;
} PE_EXPORT_DIRECTORY_ENTRY;

#pragma pack(pop)

/* PE 标准对齐固定；ArkBackendInput 目前不提供覆盖字段。 */
#define PE_SECTION_ALIGNMENT 0x1000
#define PE_FILE_ALIGNMENT 0x200

static int pe_safe_mul(size_t count, size_t elem_size, size_t* out) {
    if (elem_size == 0 || count > SIZE_MAX / elem_size) {
        return -1;
    }
    *out = count * elem_size;
    return 0;
}

static int pe_module_name_equal(const char* a, const char* b) {
    return a && b && strcmp(a, b) == 0;
}

static int pe_calc_header_size(size_t total_sections, uint32_t file_alignment, uint32_t* out) {
    uint64_t table_size = (uint64_t)total_sections * sizeof(PE_SECTION_HEADER);
    uint64_t total = (uint64_t)0x80 + 4 + sizeof(PE_COFF_HEADER) + sizeof(PE_OPTIONAL_HEADER_64) + table_size;
    uint64_t aligned = ark_backend_align_up(total, file_alignment);
    if (aligned == UINT64_MAX || aligned > UINT32_MAX) {
        return -1;
    }
    *out = (uint32_t)aligned;
    return 0;
}

static int pe_align_u32(size_t value, uint32_t alignment, uint32_t* out) {
    uint64_t aligned = ark_backend_align_up(value, alignment);
    if (aligned == UINT64_MAX || aligned > UINT32_MAX) {
        return -1;
    }
    *out = (uint32_t)aligned;
    return 0;
}

static int pe_add_size(size_t* total, uint64_t delta) {
    if (delta == UINT64_MAX || delta > SIZE_MAX || *total > SIZE_MAX - (size_t)delta) {
        return -1;
    }
    *total += (size_t)delta;
    return 0;
}

static int pe_add_aligned(size_t* total, size_t value, uint32_t alignment) {
    return pe_add_size(total, ark_backend_align_up(value, alignment));
}

static void write_dos_header(uint8_t* data) {
    PE_DOS_HEADER* dos = (PE_DOS_HEADER*)data;

    dos->e_magic = 0x5A4D;
    dos->e_cblp = 0x0090;
    dos->e_cp = 0x0003;
    dos->e_cparhdr = 0x0004;
    dos->e_minalloc = 0x0000;
    dos->e_maxalloc = 0xFFFF;
    dos->e_ss = 0x0000;
    dos->e_sp = 0x00B8;
    dos->e_csum = 0x0000;
    dos->e_ip = 0x0000;
    dos->e_cs = 0x0000;
    dos->e_lfarlc = 0x0040;
    dos->e_ovno = 0x0000;
    dos->e_lfanew = 0x00000080;

    static const uint8_t dos_stub[] = {0x0E, 0x1F, 0xBA, 0x0E, 0x00, 0xB4, 0x09, 0xCD, 0x21, 0xB8, 0x01, 0x4C, 0xCD,
                                       0x21, 0x54, 0x68, 0x69, 0x73, 0x20, 0x70, 0x72, 0x6F, 0x67, 0x72, 0x61, 0x6D,
                                       0x20, 0x63, 0x61, 0x6E, 0x6E, 0x6F, 0x74, 0x20, 0x62, 0x65, 0x20, 0x72, 0x75,
                                       0x6E, 0x20, 0x69, 0x6E, 0x20, 0x44, 0x4F, 0x53, 0x20, 0x6D, 0x6F, 0x64, 0x65,
                                       0x2E, 0x0D, 0x0D, 0x0A, 0x24, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    memcpy(data + sizeof(PE_DOS_HEADER), dos_stub, sizeof(dos_stub));
}

static void write_section_header(uint8_t* data, size_t index, const char* name, uint32_t virtual_size,
                                 uint32_t virtual_address, uint32_t size_of_raw_data, uint32_t pointer_to_raw_data,
                                 uint32_t characteristics) {
    uint32_t pe_offset = 0x80;
    uint32_t section_table_offset = pe_offset + 4 + sizeof(PE_COFF_HEADER) + sizeof(PE_OPTIONAL_HEADER_64);

    PE_SECTION_HEADER* sec = (PE_SECTION_HEADER*)(data + section_table_offset + index * sizeof(PE_SECTION_HEADER));

    memset(sec->Name, 0, 8);
    size_t name_len = strlen(name);
    if (name_len > 8) {
        fprintf(stderr, "[KRT_WARNING] PE section name '%s' truncated to 8 characters\n", name);
        name_len = 8;
    }
    memcpy(sec->Name, name, name_len);

    sec->VirtualSize = virtual_size;
    sec->VirtualAddress = virtual_address;
    sec->SizeOfRawData = size_of_raw_data;
    sec->PointerToRawData = pointer_to_raw_data;
    sec->PointerToRelocations = 0;
    sec->PointerToLinenumbers = 0;
    sec->NumberOfRelocations = 0;
    sec->NumberOfLinenumbers = 0;
    sec->Characteristics = characteristics;
}

static int pe_needs_base_relocation(const ArkResolverReloc* reloc) {
    return reloc->symbol && (reloc->type == ARK_RELOC_ABS64 || reloc->type == ARK_RELOC_ADDR32);
}

/* The PE loader uses 4 KiB blocks even when section alignment differs.
 * Preserve the order of first appearance of pages and of entries in each
 * page, without scanning all relocations once per page. */
static ArkLinkResult generate_relocation_table(const ArkBackendInput* input, const ArkSectionRvaMap* maps,
                                               uint8_t** out_data, size_t* out_size) {
    typedef struct {
        uint32_t count;
        uint32_t cursor;
    } RelocPage;
    const uint32_t page_size = 4096;
    *out_data = NULL;
    *out_size = 0;
    if (input->reloc_count && !input->relocs) {
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }
    if (input->reloc_count > SIZE_MAX / sizeof(ArkResolverReloc)) {
        return ARK_LINK_ERR_FORMAT;
    }

    uint32_t first = UINT32_MAX, last = 0;
    for (size_t i = 0; i < input->reloc_count; ++i) {
        const ArkResolverReloc* reloc = &input->relocs[i];
        if (!pe_needs_base_relocation(reloc)) {
            continue;
        }
        if (reloc->section_index >= input->section_count ||
            reloc->offset > UINT32_MAX - maps[reloc->section_index].rva) {
            return ARK_LINK_ERR_FORMAT;
        }
        uint32_t page = (maps[reloc->section_index].rva + reloc->offset) / page_size;
        if (page < first) {
            first = page;
        }
        if (page > last) {
            last = page;
        }
    }
    if (first > last) {
        return ARK_LINK_OK;
    }

    /* A 32-bit RVA can span at most 2^20 pages. No scratch space is
     * needed for images containing only relative relocations. */
    RelocPage* pages = (RelocPage*)calloc(last - first + 1, sizeof(*pages));
    if (!pages) {
        return ARK_LINK_ERR_MEMORY;
    }
    size_t total = 0;
    for (size_t i = 0; i < input->reloc_count; ++i) {
        const ArkResolverReloc* reloc = &input->relocs[i];
        if (!pe_needs_base_relocation(reloc)) {
            continue;
        }
        uint32_t rva = maps[reloc->section_index].rva + reloc->offset;
        RelocPage* page = &pages[rva / page_size - first];
        /* Each pair occupies four bytes. An odd final entry is followed
         * by a zero (IMAGE_REL_BASED_ABSOLUTE) supplied by calloc. */
        size_t extra = page->count == 0 ? sizeof(PE_BASE_RELOCATION_BLOCK) : 0;
        if (page->count % 2 == 0) {
            extra += 2 * sizeof(uint16_t);
        }
        if (total > UINT32_MAX - extra) {
            free(pages);
            return ARK_LINK_ERR_FORMAT;
        }
        total += extra;
        page->count++;
    }

    uint8_t* data = (uint8_t*)calloc(1, total);
    if (!data) {
        free(pages);
        return ARK_LINK_ERR_MEMORY;
    }
    uint32_t offset = 0;
    for (size_t i = 0; i < input->reloc_count; ++i) {
        const ArkResolverReloc* reloc = &input->relocs[i];
        if (!pe_needs_base_relocation(reloc)) {
            continue;
        }
        uint32_t rva = maps[reloc->section_index].rva + reloc->offset;
        RelocPage* page = &pages[rva / page_size - first];
        if (page->cursor == 0) {
            PE_BASE_RELOCATION_BLOCK header;
            header.PageRVA = rva - rva % page_size;
            header.BlockSize = (uint32_t)sizeof(header) + ((page->count + 1) & ~1u) * 2;
            memcpy(data + offset, &header, sizeof(header));
            page->cursor = offset + (uint32_t)sizeof(header);
            offset += header.BlockSize;
        }
        uint16_t type = reloc->type == ARK_RELOC_ADDR32 ? PE_REL_BASED_HIGHLOW : PE_REL_BASED_DIR64;
        uint16_t entry = (uint16_t)((type << 12) | (rva % page_size));
        memcpy(data + page->cursor, &entry, sizeof(entry));
        page->cursor += (uint32_t)sizeof(entry);
    }
    free(pages);
    *out_data = data;
    *out_size = total;
    return ARK_LINK_OK;
}

typedef ArkBuffer ImportTableBuilder;

static ImportTableBuilder* import_builder_create(size_t initial_capacity, uint32_t rva) {
    return ark_buffer_create(initial_capacity, rva);
}

static void import_builder_free(ImportTableBuilder* builder) {
    ark_buffer_destroy(builder);
}

static size_t import_builder_append(ImportTableBuilder* builder, const void* data, size_t len) {
    return ark_buffer_append(builder, data, len);
}

static int import_builder_get_rva(ImportTableBuilder* builder, size_t offset, uint32_t* out_rva) {
    uint32_t rva;
    if (!out_rva) {
        return -1;
    }
    rva = ark_buffer_get_rva(builder, offset);
    if (rva == UINT32_MAX) {
        return -1;
    }
    *out_rva = rva;
    return 0;
}

static uint8_t* generate_import_table(ArkBackendInput* input, uint32_t idata_rva, size_t* out_size,
                                      uint32_t* out_iat_rva, size_t* out_iat_total_entries) {
    if (!input->imports || input->import_count == 0) {
        *out_size = 0;
        *out_iat_rva = 0;
        if (out_iat_total_entries) {
            *out_iat_total_entries = 0;
        }
        return NULL;
    }

    ImportTableBuilder* builder = NULL;
    size_t module_count = 0;
    const char** modules = NULL;

    if (input->import_count > SIZE_MAX / sizeof(char*)) {
        return NULL;
    }
    modules = (const char**)calloc(input->import_count, sizeof(char*));
    if (!modules) {
        return NULL;
    }

    for (size_t i = 0; i < input->import_count; i++) {
        const char* mod = input->imports[i].module;
        if (!mod) {
            fprintf(stderr, "[KrtError] import %zu has no module name\n", i);
            continue;
        }
        int found = 0;
        for (size_t j = 0; j < module_count; j++) {
            if (pe_module_name_equal(modules[j], mod)) {
                found = 1;
                break;
            }
        }
        if (!found) {
            modules[module_count++] = mod;
        }
    }

    if (module_count == 0) {
        fprintf(stderr, "[KrtError] no usable import modules\n");
        free(modules);
        return NULL;
    }

    builder = import_builder_create(4096, idata_rva);
    if (!builder) {
        free(modules);
        return NULL;
    }

    if (module_count > SIZE_MAX / sizeof(PE_IMPORT_DIRECTORY_ENTRY) - 1) {
        goto fail;
    }
    size_t idt_offset = import_builder_append(builder, NULL, (module_count + 1) * sizeof(PE_IMPORT_DIRECTORY_ENTRY));
    if (idt_offset == (size_t)-1) {
        goto fail;
    }

    if (input->import_count > SIZE_MAX - module_count) {
        goto fail;
    }
    size_t total_entries = input->import_count + module_count;
    if (total_entries > SIZE_MAX / sizeof(PE_IMPORT_LOOKUP_ENTRY)) {
        goto fail;
    }
    size_t table_size = total_entries * sizeof(PE_IMPORT_LOOKUP_ENTRY);
    size_t padding = (8 - builder->size % 8) % 8;
    if (padding && import_builder_append(builder, NULL, padding) == (size_t)-1) {
        goto fail;
    }
    size_t all_ilt_offset = import_builder_append(builder, NULL, table_size);
    if (all_ilt_offset == (size_t)-1) {
        goto fail;
    }
    size_t all_iat_offset = import_builder_append(builder, NULL, table_size);
    if (all_iat_offset == (size_t)-1) {
        goto fail;
    }
    size_t table_index = 0;
    PE_IMPORT_DIRECTORY_ENTRY descriptor;

    for (size_t m = 0; m < module_count; m++) {
        const char* module_name = modules[m];

        size_t sym_count = 0;
        for (size_t i = 0; i < input->import_count; i++) {
            if (pe_module_name_equal(input->imports[i].module, module_name)) {
                sym_count++;
            }
        }

        size_t* sym_indices = (size_t*)malloc(sym_count * sizeof(size_t));
        if (!sym_indices) {
            goto fail;
        }

        size_t sym_idx = 0;
        for (size_t i = 0; i < input->import_count; i++) {
            if (pe_module_name_equal(input->imports[i].module, module_name)) {
                sym_indices[sym_idx++] = i;
            }
        }

        size_t name_len = strlen(module_name) + 1;
        size_t ilt_offset = all_ilt_offset + table_index * sizeof(PE_IMPORT_LOOKUP_ENTRY);
        size_t iat_offset = all_iat_offset + table_index * sizeof(PE_IMPORT_LOOKUP_ENTRY);
        table_index += sym_count + 1;

        size_t name_offset = builder->size;

        if (import_builder_append(builder, module_name, name_len) == (size_t)-1) {
            free(sym_indices);
            goto fail;
        }

        if (name_len % 2 != 0) {
            uint8_t pad = 0;
            if (import_builder_append(builder, &pad, 1) == (size_t)-1) {
                free(sym_indices);
                goto fail;
            }
        }

        for (size_t i = 0; i < sym_count; i++) {
            size_t import_idx = sym_indices[i];

            size_t hint_name_offset = builder->size;
            uint16_t hint = 0;
            if (import_builder_append(builder, &hint, sizeof(hint)) == (size_t)-1) {
                free(sym_indices);
                goto fail;
            }

            const char* sym_name = input->imports[import_idx].symbol;
            if (!sym_name) {
                fprintf(stderr, "[KrtError] import %zu has no symbol name\n", import_idx);
                free(sym_indices);
                goto fail;
            }
            size_t sym_name_len = strlen(sym_name) + 1;
            if (import_builder_append(builder, sym_name, sym_name_len) == (size_t)-1) {
                free(sym_indices);
                goto fail;
            }

            if (sym_name_len % 2 != 0) {
                uint8_t pad = 0;
                if (import_builder_append(builder, &pad, 1) == (size_t)-1) {
                    free(sym_indices);
                    goto fail;
                }
            }

            uint32_t entry_rva = 0;
            if (import_builder_get_rva(builder, hint_name_offset, &entry_rva) != 0 ||
                import_builder_get_rva(builder, iat_offset + i * sizeof(uint64_t),
                                       &input->imports[import_idx].iat_rva) != 0) {
                free(sym_indices);
                goto fail;
            }
            uint64_t entry_value = entry_rva;

            memcpy(builder->data + ilt_offset + i * sizeof(entry_value), &entry_value, sizeof(entry_value));

            memcpy(builder->data + iat_offset + i * sizeof(entry_value), &entry_value, sizeof(entry_value));
        }

        free(sym_indices);

        uint32_t ilt_rva = 0;
        uint32_t name_rva = 0;
        uint32_t iat_rva = 0;
        if (import_builder_get_rva(builder, ilt_offset, &ilt_rva) != 0 ||
            import_builder_get_rva(builder, name_offset, &name_rva) != 0 ||
            import_builder_get_rva(builder, iat_offset, &iat_rva) != 0) {
            goto fail;
        }
        descriptor.ImportLookupTableRVA = ilt_rva;
        descriptor.TimeDateStamp = 0;
        descriptor.ForwarderChain = 0;
        descriptor.NameRVA = name_rva;
        descriptor.ImportAddressTableRVA = iat_rva;
        memcpy(builder->data + idt_offset + m * sizeof(descriptor), &descriptor, sizeof(descriptor));
    }

    memcpy(&descriptor, builder->data + idt_offset, sizeof(descriptor));

    *out_size = builder->size;
    *out_iat_rva = descriptor.ImportAddressTableRVA;

    if (out_iat_total_entries) {
        *out_iat_total_entries = total_entries;
    }

    uint8_t* result = (uint8_t*)malloc(builder->size);
    if (result) {
        memcpy(result, builder->data, builder->size);
    }

    import_builder_free(builder);
    free(modules);
    return result;

fail:
    import_builder_free(builder);
    free(modules);
    return NULL;
}

typedef ArkBuffer ExportTableBuilder;

static ExportTableBuilder* export_builder_create(size_t initial_capacity, uint32_t base_rva) {
    return ark_buffer_create(initial_capacity, base_rva);
}

static void export_builder_free(ExportTableBuilder* builder) {
    ark_buffer_destroy(builder);
}

static size_t export_builder_append(ExportTableBuilder* builder, const void* data, size_t size) {
    return ark_buffer_append(builder, data, size);
}

static int export_builder_get_rva(ExportTableBuilder* builder, size_t offset, uint32_t* out_rva) {
    uint32_t rva;
    if (!out_rva) {
        return -1;
    }
    rva = ark_buffer_get_rva(builder, offset);
    if (rva == UINT32_MAX) {
        return -1;
    }
    *out_rva = rva;
    return 0;
}

static int compare_export_entries(const void* a, const void* b) {
    const ArkExportEntry* ea = (const ArkExportEntry*)a;
    const ArkExportEntry* eb = (const ArkExportEntry*)b;
    return strcmp(ea->name, eb->name);
}

static uint8_t* generate_export_table(ArkBackendInput* input, uint32_t edata_rva, size_t* out_size,
                                      ArkSectionRvaMap* section_maps) {
    if (!input->exports || input->export_count == 0) {
        *out_size = 0;
        return NULL;
    }

    size_t export_size = 0;
    if (pe_safe_mul(input->export_count, sizeof(ArkExportEntry), &export_size) != 0) {
        return NULL;
    }
    for (size_t i = 0; i < input->export_count; i++) {
        if (!input->exports[i].name) {
            fprintf(stderr, "[KrtError] export %zu has no name\n", i);
            *out_size = 0;
            return NULL;
        }
    }

    ExportTableBuilder* builder = export_builder_create(4096, edata_rva);
    if (!builder) {
        return NULL;
    }

    ArkExportEntry* sorted_exports = NULL;
    sorted_exports = (ArkExportEntry*)malloc(export_size);
    if (!sorted_exports) {
        goto fail;
    }
    memcpy(sorted_exports, input->exports, export_size);
    qsort(sorted_exports, input->export_count, sizeof(ArkExportEntry), compare_export_entries);

    size_t count = input->export_count;
    size_t edt_size = sizeof(PE_EXPORT_DIRECTORY_ENTRY);
    size_t eat_size = 0;
    size_t ent_size = 0;
    size_t eot_size = 0;
    if (pe_safe_mul(count, sizeof(uint32_t), &eat_size) != 0 || pe_safe_mul(count, sizeof(uint32_t), &ent_size) != 0 ||
        pe_safe_mul(count, sizeof(uint16_t), &eot_size) != 0) {
        goto fail;
    }

    const char* dll_name = input->export_name ? input->export_name : "exported.dll";
    size_t dll_name_len = strlen(dll_name) + 1;

    size_t edt_offset = export_builder_append(builder, NULL, edt_size);
    size_t eat_offset = export_builder_append(builder, NULL, eat_size);
    size_t ent_offset = export_builder_append(builder, NULL, ent_size);
    size_t eot_offset = export_builder_append(builder, NULL, eot_size);
    size_t dll_name_offset = export_builder_append(builder, dll_name, dll_name_len);

    if (edt_offset == (size_t)-1 || eat_offset == (size_t)-1 || ent_offset == (size_t)-1 || eot_offset == (size_t)-1 ||
        dll_name_offset == (size_t)-1) {
        goto fail;
    }

    size_t name_lens_size = 0;
    size_t name_offsets_size = 0;
    if (pe_safe_mul(count, sizeof(size_t), &name_lens_size) != 0 ||
        pe_safe_mul(count, sizeof(size_t), &name_offsets_size) != 0) {
        goto fail;
    }

    size_t* name_lens = (size_t*)malloc(name_lens_size);
    if (!name_lens) {
        goto fail;
    }
    for (size_t i = 0; i < count; i++) {
        name_lens[i] = strlen(sorted_exports[i].name) + 1;
    }

    size_t* name_offsets = (size_t*)malloc(name_offsets_size);
    if (!name_offsets) {
        free(name_lens);
        goto fail;
    }
    for (size_t i = 0; i < count; i++) {
        name_offsets[i] = export_builder_append(builder, NULL, name_lens[i]);
        if (name_offsets[i] == (size_t)-1) {
            free(name_offsets);
            free(name_lens);
            goto fail;
        }
    }

    uint8_t* eat = builder->data + eat_offset;
    uint8_t* ent = builder->data + ent_offset;
    uint8_t* eot = builder->data + eot_offset;

    for (size_t i = 0; i < count; i++) {
        ArkExportEntry* exp = &sorted_exports[i];
        memcpy(builder->data + name_offsets[i], exp->name, name_lens[i]);

        if (exp->ordinal < input->export_ordinal_base) {
            fprintf(stderr, "[KrtError] export ordinal %u below base %u\n", exp->ordinal, input->export_ordinal_base);
            free(name_lens);
            free(name_offsets);
            goto fail;
        }
        uint64_t ordinal_idx = (uint64_t)exp->ordinal - input->export_ordinal_base;
        if (ordinal_idx >= count) {
            fprintf(stderr, "[KrtError] export ordinal index %llu out of range\n", (unsigned long long)ordinal_idx);
            free(name_lens);
            free(name_offsets);
            goto fail;
        }
        if (ordinal_idx > UINT16_MAX) {
            fprintf(stderr, "[KrtError] export ordinal index %llu exceeds 16 bits\n", (unsigned long long)ordinal_idx);
            free(name_lens);
            free(name_offsets);
            goto fail;
        }
        uint32_t name_rva = 0;
        if (export_builder_get_rva(builder, name_offsets[i], &name_rva) != 0) {
            free(name_lens);
            free(name_offsets);
            goto fail;
        }
        uint16_t ordinal = (uint16_t)ordinal_idx;
        memcpy(ent + i * sizeof(name_rva), &name_rva, sizeof(name_rva));
        memcpy(eot + i * sizeof(ordinal), &ordinal, sizeof(ordinal));
        uint32_t address;

        if (exp->section_index < input->section_count) {
            uint64_t address64 = (uint64_t)section_maps[exp->section_index].rva + exp->offset;
            if (address64 > UINT32_MAX) {
                fprintf(stderr, "[KrtError] export address overflow\n");
                free(name_lens);
                free(name_offsets);
                goto fail;
            }
            address = (uint32_t)address64;
        } else {
            if (exp->value > UINT32_MAX) {
                fprintf(stderr, "[KrtError] export value %llu exceeds 32 bits\n", (unsigned long long)exp->value);
                free(name_lens);
                free(name_offsets);
                goto fail;
            }
            address = (uint32_t)exp->value;
        }
        memcpy(eat + ordinal_idx * sizeof(address), &address, sizeof(address));
    }

    free(name_lens);
    free(name_offsets);

    PE_EXPORT_DIRECTORY_ENTRY* edt = (PE_EXPORT_DIRECTORY_ENTRY*)(builder->data + edt_offset);
    edt->ExportFlags = 0;
    edt->TimeDateStamp = 0;
    edt->MajorVersion = 0;
    edt->MinorVersion = 0;
    uint32_t dll_name_rva = 0;
    uint32_t eat_rva = 0;
    uint32_t ent_rva = 0;
    uint32_t eot_rva = 0;
    if (export_builder_get_rva(builder, dll_name_offset, &dll_name_rva) != 0 ||
        export_builder_get_rva(builder, eat_offset, &eat_rva) != 0 ||
        export_builder_get_rva(builder, ent_offset, &ent_rva) != 0 ||
        export_builder_get_rva(builder, eot_offset, &eot_rva) != 0) {
        goto fail;
    }
    edt->NameRVA = dll_name_rva;
    edt->OrdinalBase = input->export_ordinal_base;
    if (input->export_count > UINT32_MAX) {
        fprintf(stderr, "[KrtError] export count exceeds 32 bits\n");
        goto fail;
    }
    edt->AddressTableEntries = (uint32_t)input->export_count;
    edt->NumberOfNamePointers = (uint32_t)input->export_count;
    edt->ExportAddressTableRVA = eat_rva;
    edt->NamePointerRVA = ent_rva;
    edt->OrdinalTableRVA = eot_rva;

    *out_size = builder->size;

    uint8_t* result = (uint8_t*)malloc(builder->size);
    if (result) {
        memcpy(result, builder->data, builder->size);
    }

    free(sorted_exports);
    export_builder_free(builder);
    return result;

fail:
    free(sorted_exports);
    export_builder_free(builder);
    return NULL;
}

typedef struct PeLinkState {
    ArkLinkContext* ctx;
    ArkBackendInput* input;
    ArkBackendOutput* output;
    ArkImageLayout* layout;
    ArkSectionRvaMap* temp_maps;
    uint8_t* reloc_data;
    size_t reloc_data_size;
    uint8_t* import_data;
    size_t import_data_size;
    uint8_t* export_data;
    size_t export_data_size;
    uint32_t idata_rva;
    uint32_t import_iat_rva;
    size_t import_iat_total_entries;
    uint32_t edata_rva;
    uint32_t reloc_rva;
    uint32_t thunk_rva;
    size_t thunk_size;
    uint32_t headers_size;
    uint32_t image_size;
    size_t total_file_size;
    size_t total_sections;
    uint32_t idata_raw_size;
    uint32_t edata_raw_size;
    uint32_t reloc_raw_size;
    uint32_t entry_point_rva;
    int has_reloc_section;
    int has_idata_section;
    int has_edata_section;
    int has_import_thunks;
} PeLinkState;

static void pe_link_cleanup(PeLinkState* state) {
    ark_layout_destroy(state->layout);
    state->layout = NULL;
    free(state->temp_maps);
    state->temp_maps = NULL;
    free(state->reloc_data);
    state->reloc_data = NULL;
    free(state->import_data);
    state->import_data = NULL;
    free(state->export_data);
    state->export_data = NULL;
}

static ArkLinkResult pe_link_fail(PeLinkState* state, ArkLinkResult result) {
    free(state->output->data);
    free(state->output->section_maps);
    memset(state->output, 0, sizeof(*state->output));
    pe_link_cleanup(state);
    return result;
}

static ArkLinkResult pe_validate_sections(const ArkBackendInput* input) {
    for (size_t i = 0; i < input->section_count; i++) {
        if (input->sections[i].kind == ARK_SECTION_TDATA || input->sections[i].kind == ARK_SECTION_TBSS) {
            return ARK_LINK_ERR_UNSUPPORTED;
        }
        if (input->sections[i].size > UINT32_MAX) {
            return ARK_LINK_ERR_FORMAT;
        }
    }
    return ARK_LINK_OK;
}

static ArkLinkResult pe_prepare_layout(PeLinkState* state) {
    ArkBackendInput* input = state->input;
    const uint32_t section_alignment = PE_SECTION_ALIGNMENT;
    const uint32_t file_alignment = PE_FILE_ALIGNMENT;

    state->layout = ark_layout_create(input, section_alignment, file_alignment);
    if (!state->layout) {
        return ARK_LINK_ERR_MEMORY;
    }
    /* Group permissions before assigning addresses. The final PE writer can
     * merge same-permission ranges without exposing a section per input. */
    uint64_t next_address = state->layout->image_base + section_alignment;
    for (int group = 1; group <= 4; group++) {
        for (size_t i = 0; i < input->section_count; i++) {
            int kind = input->sections[i].kind;
            if (kind == ARK_SECTION_UNKNOWN) {
                kind = ARK_SECTION_DATA;
            }
            if (kind != group) {
                continue;
            }
            ArkSectionLayout* section = &state->layout->sections[i];
            uint64_t alignment = section->alignment > section_alignment ? section->alignment : section_alignment;
            next_address = ark_backend_align_up(next_address, alignment);
            section->virtual_address = next_address;
            uint64_t extent = ark_backend_align_up(section->virtual_size, section_alignment);
            if (next_address == SIZE_MAX || extent == SIZE_MAX || next_address > UINT64_MAX - extent) {
                return ARK_LINK_ERR_FORMAT;
            }
            next_address += extent;
        }
    }
    state->layout->image_size = next_address - state->layout->image_base;
    if (state->layout->image_size > UINT32_MAX) {
        fprintf(stderr, "[KrtError] PE image exceeds 4 GiB\n");
        return ARK_LINK_ERR_FORMAT;
    }

    size_t temp_maps_size = 0;
    if (pe_safe_mul(input->section_count, sizeof(ArkSectionRvaMap), &temp_maps_size) != 0) {
        return ARK_LINK_ERR_FORMAT;
    }
    state->temp_maps = (ArkSectionRvaMap*)calloc(temp_maps_size, 1);
    if (!state->temp_maps) {
        return ARK_LINK_ERR_MEMORY;
    }
    for (size_t i = 0; i < input->section_count; i++) {
        const ArkSectionLayout* sec = ark_layout_get_section(state->layout, i);
        if (sec) {
            if (sec->virtual_size > UINT32_MAX || sec->virtual_address - state->layout->image_base > UINT32_MAX) {
                fprintf(stderr, "[KrtError] section %zu address or size exceeds 32 bits\n", i);
                return ARK_LINK_ERR_FORMAT;
            }
            state->temp_maps[i].rva = (uint32_t)(sec->virtual_address - state->layout->image_base);
            state->temp_maps[i].size = (uint32_t)sec->virtual_size;
        }
    }
    return generate_relocation_table(input, state->temp_maps, &state->reloc_data, &state->reloc_data_size);
}

static ArkLinkResult pe_build_directories(PeLinkState* state) {
    ArkBackendInput* input = state->input;
    const uint32_t section_alignment = PE_SECTION_ALIGNMENT;
    const uint32_t file_alignment = PE_FILE_ALIGNMENT;

    uint64_t idata_rva64 = state->layout->image_size;
    if (idata_rva64 > UINT32_MAX) {
        fprintf(stderr, "[KrtError] import directory RVA exceeds 32 bits\n");
        return ARK_LINK_ERR_FORMAT;
    }
    state->idata_rva = (uint32_t)idata_rva64;
    if (input->import_count > 0) {
        state->import_data = generate_import_table(input, state->idata_rva, &state->import_data_size,
                                                   &state->import_iat_rva, &state->import_iat_total_entries);
        if (!state->import_data) {
            return ARK_LINK_ERR_MEMORY;
        }
    }

    uint64_t edata_aligned = ark_backend_align_up(state->import_data_size, section_alignment);
    if (edata_aligned > UINT32_MAX || idata_rva64 > UINT32_MAX - edata_aligned) {
        fprintf(stderr, "[KrtError] export directory RVA overflow\n");
        return ARK_LINK_ERR_FORMAT;
    }
    state->edata_rva = (uint32_t)(idata_rva64 + edata_aligned);
    if (input->export_count > (size_t)UINT16_MAX + 1) {
        fprintf(stderr, "[KrtError] export count exceeds 65536\n");
        return ARK_LINK_ERR_FORMAT;
    }
    if (input->export_count > 0) {
        state->export_data = generate_export_table(input, state->edata_rva, &state->export_data_size, state->temp_maps);
        if (!state->export_data) {
            return ARK_LINK_ERR_MEMORY;
        }
    }

    state->has_reloc_section = (state->reloc_data_size > 0);
    state->has_idata_section = (state->import_data_size > 0);
    state->has_edata_section = (state->export_data_size > 0);
    state->has_import_thunks = state->has_idata_section;
    if (input->import_count > UINT32_MAX / 16) {
        return ARK_LINK_ERR_FORMAT;
    }
    state->thunk_size = state->has_import_thunks ? input->import_count * 16 : 0;
    state->total_sections = input->section_count + state->has_idata_section + state->has_edata_section +
                            state->has_reloc_section + state->has_import_thunks;

    if (pe_calc_header_size(state->total_sections, file_alignment, &state->headers_size) != 0) {
        return ARK_LINK_ERR_FORMAT;
    }
    state->image_size = (uint32_t)ark_layout_calc_total_size(state->layout, 1);

    size_t total_file_size = state->headers_size;
    for (size_t i = 0; i < input->section_count; i++) {
        const ArkSectionLayout* sec = ark_layout_get_section(state->layout, i);
        if (sec && sec->segment_type != ARK_SEGMENT_BSS) {
            if (pe_add_aligned(&total_file_size, sec->file_size, file_alignment) != 0) {
                fprintf(stderr, "[KrtError] PE file size overflow\n");
                return ARK_LINK_ERR_FORMAT;
            }
        }
    }
    if (state->has_idata_section && pe_add_aligned(&total_file_size, state->import_data_size, file_alignment) != 0) {
        fprintf(stderr, "[KrtError] PE file size overflow\n");
        return ARK_LINK_ERR_FORMAT;
    }
    if (state->has_edata_section && pe_add_aligned(&total_file_size, state->export_data_size, file_alignment) != 0) {
        fprintf(stderr, "[KrtError] PE file size overflow\n");
        return ARK_LINK_ERR_FORMAT;
    }
    if (state->has_reloc_section && pe_add_aligned(&total_file_size, state->reloc_data_size, file_alignment) != 0) {
        fprintf(stderr, "[KrtError] PE file size overflow\n");
        return ARK_LINK_ERR_FORMAT;
    }
    if ((state->has_import_thunks && pe_add_aligned(&total_file_size, state->thunk_size, file_alignment) != 0) ||
        total_file_size > UINT32_MAX) {
        return ARK_LINK_ERR_FORMAT;
    }
    state->total_file_size = total_file_size;

    state->output->data = (uint8_t*)calloc(1, total_file_size);
    if (!state->output->data) {
        return ARK_LINK_ERR_MEMORY;
    }
    state->output->size = total_file_size;
    state->output->image_base = state->layout->image_base;

    size_t section_maps_size = 0;
    if (pe_safe_mul(state->total_sections, sizeof(ArkSectionRvaMap), &section_maps_size) != 0) {
        return ARK_LINK_ERR_FORMAT;
    }
    state->output->section_maps = (ArkSectionRvaMap*)calloc(section_maps_size, 1);
    if (!state->output->section_maps) {
        return ARK_LINK_ERR_MEMORY;
    }
    state->output->section_count = state->total_sections;
    return ARK_LINK_OK;
}

static ArkLinkResult pe_write_headers(PeLinkState* state) {
    ArkBackendInput* input = state->input;
    const uint32_t section_alignment = PE_SECTION_ALIGNMENT;
    const uint32_t file_alignment = PE_FILE_ALIGNMENT;

    write_dos_header(state->output->data);

    /* There is no implicit DllMain. Exported functions initialize globals lazily. */
    state->entry_point_rva = 0;
    if (input->output_type != ARK_OUTPUT_SHARED_LIB || input->entry_section != UINT32_MAX) {
        const ArkSectionLayout* entry = ark_layout_get_section(state->layout, input->entry_section);
        if (!entry || input->entry_section >= input->section_count) {
            fprintf(stderr, "[KrtError] entry section %u out of range\n", input->entry_section);
            return ARK_LINK_ERR_FORMAT;
        }
        uint64_t rva = entry->virtual_address - state->layout->image_base + input->entry_offset;
        if (rva > UINT32_MAX) {
            return ARK_LINK_ERR_FORMAT;
        }
        state->entry_point_rva = (uint32_t)rva;
    }

    state->reloc_rva = 0;
    if (state->has_reloc_section) {
        uint64_t reloc_aligned = ark_backend_align_up(state->export_data_size, section_alignment);
        if (reloc_aligned > UINT32_MAX || (uint64_t)state->edata_rva > UINT32_MAX - reloc_aligned) {
            fprintf(stderr, "[KrtError] relocation directory RVA overflow\n");
            return ARK_LINK_ERR_FORMAT;
        }
        state->reloc_rva = (uint32_t)((uint64_t)state->edata_rva + reloc_aligned);
    }
    uint64_t thunk_start =
        state->has_reloc_section
            ? (uint64_t)state->reloc_rva + ark_backend_align_up(state->reloc_data_size, section_alignment)
            : (uint64_t)state->edata_rva + ark_backend_align_up(state->export_data_size, section_alignment);
    if (thunk_start > UINT32_MAX) {
        return ARK_LINK_ERR_FORMAT;
    }
    state->thunk_rva = (uint32_t)thunk_start;
    /* Loader-visible synthetic sections belong to the mapped image too. */
    uint64_t mapped_end = state->image_size;
    const uint64_t synthetic_ends[] = {(uint64_t)state->idata_rva + state->import_data_size,
                                       (uint64_t)state->edata_rva + state->export_data_size,
                                       (uint64_t)state->reloc_rva + state->reloc_data_size,
                                       state->has_import_thunks ? (uint64_t)state->thunk_rva + state->thunk_size : 0};
    for (size_t i = 0; i < sizeof(synthetic_ends) / sizeof(synthetic_ends[0]); ++i) {
        if (synthetic_ends[i] > mapped_end) {
            mapped_end = synthetic_ends[i];
        }
    }
    mapped_end = (mapped_end + section_alignment - 1) & ~(uint64_t)(section_alignment - 1);
    if (mapped_end > UINT32_MAX) {
        return ARK_LINK_ERR_FORMAT;
    }
    state->image_size = (uint32_t)mapped_end;

    state->idata_raw_size = 0;
    state->edata_raw_size = 0;
    state->reloc_raw_size = 0;
    if (state->has_idata_section) {
        if (pe_align_u32(state->import_data_size, file_alignment, &state->idata_raw_size) != 0) {
            fprintf(stderr, "[KrtError] import section size overflow\n");
            return ARK_LINK_ERR_FORMAT;
        }
    }
    if (state->has_edata_section) {
        if (pe_align_u32(state->export_data_size, file_alignment, &state->edata_raw_size) != 0) {
            fprintf(stderr, "[KrtError] export section size overflow\n");
            return ARK_LINK_ERR_FORMAT;
        }
    }
    if (state->has_reloc_section) {
        if (pe_align_u32(state->reloc_data_size, file_alignment, &state->reloc_raw_size) != 0) {
            fprintf(stderr, "[KrtError] relocation section size overflow\n");
            return ARK_LINK_ERR_FORMAT;
        }
    }

    uint32_t pe_offset = 0x80;
    uint8_t* pe_sig_ptr = state->output->data + pe_offset;
    const uint32_t signature = PE_SIGNATURE;
    memcpy(pe_sig_ptr, &signature, sizeof(signature));

    PE_COFF_HEADER* coff = (PE_COFF_HEADER*)(state->output->data + pe_offset + 4);
    coff->Machine = PE_MACHINE_AMD64;
    if (state->total_sections > UINT16_MAX) {
        fprintf(stderr, "[KrtError] PE section count %zu exceeds 16 bits\n", state->total_sections);
        return ARK_LINK_ERR_FORMAT;
    }
    coff->NumberOfSections = (uint16_t)state->total_sections;
    coff->TimeDateStamp = 0;
    coff->PointerToSymbolTable = 0;
    coff->NumberOfSymbols = 0;
    coff->SizeOfOptionalHeader = sizeof(PE_OPTIONAL_HEADER_64);
    uint32_t characteristics = PE_CHAR_EXECUTABLE_IMAGE | PE_CHAR_LARGE_ADDRESS_AWARE | PE_CHAR_DEBUG_STRIPPED;
    if (input->output_type == ARK_OUTPUT_SHARED_LIB) {
        characteristics |= PE_CHAR_DLL;
    }
    coff->Characteristics = characteristics;

    size_t opt_offset = pe_offset + 4 + sizeof(PE_COFF_HEADER);
    if (opt_offset + sizeof(PE_OPTIONAL_HEADER_64) > state->total_file_size) {
        fprintf(stderr, "[KrtError] PE optional header exceeds image\n");
        return ARK_LINK_ERR_FORMAT;
    }
    uint8_t* opt_ptr = state->output->data + opt_offset;
    PE_OPTIONAL_HEADER_64* opt = (PE_OPTIONAL_HEADER_64*)opt_ptr;
    opt->Magic = PE_OPT_HDR_MAGIC_PE32_PLUS;
    opt->MajorLinkerVersion = 1;
    opt->MinorLinkerVersion = 0;

    uint64_t size_of_code = ark_backend_align_up(state->thunk_size, file_alignment);
    for (size_t i = 0; i < input->section_count; i++) {
        if (input->sections[i].kind == ARK_SECTION_CODE) {
            uint64_t aligned_size = ark_backend_align_up(input->sections[i].size, file_alignment);
            if (aligned_size > UINT32_MAX || size_of_code > UINT32_MAX - aligned_size) {
                fprintf(stderr, "[KrtError] SizeOfCode overflow\n");
                return ARK_LINK_ERR_FORMAT;
            }
            size_of_code += aligned_size;
        }
    }
    opt->SizeOfCode = (uint32_t)size_of_code;

    uint64_t size_of_initialized_data = 0;
    for (size_t i = 0; i < input->section_count; i++) {
        if (input->sections[i].kind != ARK_SECTION_CODE && input->sections[i].kind != ARK_SECTION_BSS) {
            uint64_t aligned_size = ark_backend_align_up(input->sections[i].size, file_alignment);
            if (aligned_size > UINT32_MAX || size_of_initialized_data > UINT32_MAX - aligned_size) {
                fprintf(stderr, "[KrtError] SizeOfInitializedData overflow\n");
                return ARK_LINK_ERR_FORMAT;
            }
            size_of_initialized_data += aligned_size;
        }
    }
    size_of_initialized_data += (uint64_t)state->idata_raw_size + state->edata_raw_size + state->reloc_raw_size;
    if (size_of_initialized_data > UINT32_MAX) {
        return ARK_LINK_ERR_FORMAT;
    }
    opt->SizeOfInitializedData = (uint32_t)size_of_initialized_data;

    opt->SizeOfUninitializedData = 0;
    for (size_t i = 0; i < input->section_count; i++) {
        if (input->sections[i].kind == ARK_SECTION_BSS) {
            opt->SizeOfUninitializedData += (uint32_t)input->sections[i].size;
        }
    }
    opt->AddressOfEntryPoint = state->entry_point_rva;
    opt->BaseOfCode = 0;
    for (size_t i = 0; i < input->section_count; i++) {
        if (input->sections[i].kind == ARK_SECTION_CODE) {
            opt->BaseOfCode = state->temp_maps[i].rva;
            break;
        }
    }
    opt->ImageBase = state->output->image_base;
    opt->SectionAlignment = section_alignment;
    opt->FileAlignment = file_alignment;
    opt->MajorOperatingSystemVersion = 6;
    opt->MinorOperatingSystemVersion = 0;
    opt->MajorImageVersion = 0;
    opt->MinorImageVersion = 0;
    opt->MajorSubsystemVersion = 6;
    opt->MinorSubsystemVersion = 0;
    opt->Win32VersionValue = 0;
    opt->SizeOfImage = state->image_size;
    opt->SizeOfHeaders = state->headers_size;
    opt->CheckSum = 0;
    opt->Subsystem = input->subsystem ? input->subsystem : PE_SUBSYSTEM_WINDOWS_CUI;
    opt->DllCharacteristics = 0x0120;
    opt->SizeOfStackReserve = input->stack_size ? input->stack_size : 0x4000000;
    opt->SizeOfStackCommit = 0x1000;
    opt->SizeOfHeapReserve = 0x100000;
    opt->SizeOfHeapCommit = 0x1000;
    opt->LoaderFlags = 0;
    opt->NumberOfRvaAndSizes = 16;
    for (int i = 0; i < 16; i++) {
        opt->DataDirectory[i].VirtualAddress = 0;
        opt->DataDirectory[i].Size = 0;
    }
    if (state->has_edata_section) {
        opt->DataDirectory[PE_DD_EXPORT].VirtualAddress = state->edata_rva;
        opt->DataDirectory[PE_DD_EXPORT].Size = (uint32_t)state->export_data_size;
    }
    if (state->has_idata_section) {
        opt->DataDirectory[PE_DD_IMPORT].VirtualAddress = state->idata_rva;
        opt->DataDirectory[PE_DD_IMPORT].Size = (uint32_t)state->import_data_size;
        /* The import builder reserves one IAT slot per import plus one
         * terminator per module; the data directory describes that array. */
        uint64_t iat_size = state->import_iat_total_entries * sizeof(PE_IMPORT_LOOKUP_ENTRY);
        if (iat_size > UINT32_MAX) {
            fprintf(stderr, "[KrtError] IAT directory size exceeds 32 bits\n");
            return ARK_LINK_ERR_FORMAT;
        }
        opt->DataDirectory[PE_DD_IAT].VirtualAddress = state->import_iat_rva;
        opt->DataDirectory[PE_DD_IAT].Size = (uint32_t)iat_size;
    }
    if (state->has_reloc_section) {
        opt->DataDirectory[PE_DD_BASE_RELOCATION].VirtualAddress = state->reloc_rva;
        opt->DataDirectory[PE_DD_BASE_RELOCATION].Size = (uint32_t)state->reloc_data_size;
    }
    return ARK_LINK_OK;
}

static ArkLinkResult pe_write_sections(PeLinkState* state) {
    ArkBackendInput* input = state->input;
    const uint32_t file_alignment = PE_FILE_ALIGNMENT;
    uint32_t current_file_offset = state->headers_size;

    for (size_t i = 0; i < input->section_count; i++) {
        ArkSectionBuffer* sec = &input->sections[i];
        if (sec->size > UINT32_MAX) {
            fprintf(stderr, "[KrtError] section %zu size exceeds 32 bits\n", i);
            return ARK_LINK_ERR_FORMAT;
        }
        uint32_t virtual_size = (uint32_t)sec->size;
        uint32_t virtual_address = state->temp_maps[i].rva;
        uint64_t raw_aligned = sec->kind == ARK_SECTION_BSS ? 0 : ark_backend_align_up(sec->size, file_alignment);
        if (raw_aligned == UINT64_MAX || raw_aligned > UINT32_MAX) {
            fprintf(stderr, "[KrtError] section %zu raw size overflow\n", i);
            return ARK_LINK_ERR_FORMAT;
        }
        uint32_t raw_size = (uint32_t)raw_aligned;
        uint32_t raw_offset = raw_size ? current_file_offset : 0;

        uint32_t characteristics = PE_SCN_MEM_READ;
        if (sec->flags & ARK_SECTION_EXEC) {
            characteristics |= PE_SCN_CNT_CODE | PE_SCN_MEM_EXECUTE;
        }
        if (sec->flags & ARK_SECTION_WRITE) {
            characteristics |= PE_SCN_MEM_WRITE;
        }
        if (!(sec->flags & ARK_SECTION_EXEC) && (sec->flags & ARK_SECTION_READ)) {
            characteristics |=
                sec->kind == ARK_SECTION_BSS ? PE_SCN_CNT_UNINITIALIZED_DATA : PE_SCN_CNT_INITIALIZED_DATA;
        }

        char section_name[9] = {0};
        if (sec->kind == ARK_SECTION_CODE) {
            strcpy(section_name, ".text");
        } else if (sec->kind == ARK_SECTION_DATA) {
            strcpy(section_name, ".data");
        } else if (sec->kind == ARK_SECTION_RODATA) {
            strcpy(section_name, ".rdata");
        } else {
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-truncation"
            int written = snprintf(section_name, sizeof(section_name), "s%lu", (unsigned long)i);
#pragma GCC diagnostic pop
            if (written < 0 || (size_t)written >= sizeof(section_name)) {
                fprintf(stderr, "[KrtError] section %zu name exceeds 8 characters\n", i);
                return ARK_LINK_ERR_FORMAT;
            }
        }
        write_section_header(state->output->data, i, section_name, virtual_size, virtual_address, raw_size, raw_offset,
                             characteristics);

        state->output->section_maps[i].rva = virtual_address;
        state->output->section_maps[i].size = virtual_size;
        state->output->section_maps[i].file_offset = raw_offset;
        state->output->section_maps[i].flags = sec->flags;

        if (raw_size && !sec->data) {
            fprintf(stderr, "[KrtError] section %zu has no data\n", i);
            return ARK_LINK_ERR_FORMAT;
        }
        if (raw_size) {
            if ((uint64_t)raw_offset + sec->size > state->output->size) {
                fprintf(stderr, "[KrtError] section %zu data exceeds image\n", i);
                return ARK_LINK_ERR_FORMAT;
            }
            memcpy(state->output->data + raw_offset, sec->data, sec->size);
        }
        if ((uint64_t)current_file_offset + raw_size > state->output->size) {
            fprintf(stderr, "[KrtError] section %zu file offset exceeds image\n", i);
            return ARK_LINK_ERR_FORMAT;
        }
        current_file_offset += raw_size;
    }

    if (state->has_idata_section) {
        uint32_t idata_section_idx = (uint32_t)input->section_count;
        uint32_t idata_file_offset = current_file_offset;
        write_section_header(state->output->data, idata_section_idx, ".idata", (uint32_t)state->import_data_size,
                             state->idata_rva, state->idata_raw_size, idata_file_offset,
                             PE_SCN_CNT_INITIALIZED_DATA | PE_SCN_MEM_READ);
        state->output->section_maps[idata_section_idx].rva = state->idata_rva;
        state->output->section_maps[idata_section_idx].size = (uint32_t)state->import_data_size;
        state->output->section_maps[idata_section_idx].file_offset = idata_file_offset;
        state->output->section_maps[idata_section_idx].flags = ARK_SECTION_READ;
        if (state->import_data) {
            if ((uint64_t)idata_file_offset + state->import_data_size > state->output->size) {
                fprintf(stderr, "[KrtError] import data exceeds image\n");
                return ARK_LINK_ERR_FORMAT;
            }
            memcpy(state->output->data + idata_file_offset, state->import_data, state->import_data_size);
        }
        current_file_offset += state->idata_raw_size;
    }

    if (state->has_edata_section) {
        uint32_t edata_section_idx = (uint32_t)(input->section_count + (state->has_idata_section ? 1 : 0));
        uint32_t edata_file_offset = current_file_offset;
        write_section_header(state->output->data, edata_section_idx, ".edata", (uint32_t)state->export_data_size,
                             state->edata_rva, state->edata_raw_size, edata_file_offset,
                             PE_SCN_CNT_INITIALIZED_DATA | PE_SCN_MEM_READ);
        state->output->section_maps[edata_section_idx].rva = state->edata_rva;
        state->output->section_maps[edata_section_idx].size = (uint32_t)state->export_data_size;
        state->output->section_maps[edata_section_idx].file_offset = edata_file_offset;
        state->output->section_maps[edata_section_idx].flags = ARK_SECTION_READ;
        if (state->export_data) {
            if ((uint64_t)edata_file_offset + state->export_data_size > state->output->size) {
                fprintf(stderr, "[KrtError] export data exceeds image\n");
                return ARK_LINK_ERR_FORMAT;
            }
            memcpy(state->output->data + edata_file_offset, state->export_data, state->export_data_size);
        }
        current_file_offset += state->edata_raw_size;
    }

    if (state->has_reloc_section) {
        uint32_t reloc_section_idx =
            (uint32_t)(input->section_count + (state->has_idata_section ? 1 : 0) + (state->has_edata_section ? 1 : 0));
        uint32_t reloc_file_offset = current_file_offset;
        write_section_header(state->output->data, reloc_section_idx, ".reloc", (uint32_t)state->reloc_data_size,
                             state->reloc_rva, state->reloc_raw_size, reloc_file_offset,
                             PE_SCN_CNT_INITIALIZED_DATA | PE_SCN_MEM_READ);
        state->output->section_maps[reloc_section_idx].rva = state->reloc_rva;
        state->output->section_maps[reloc_section_idx].size = (uint32_t)state->reloc_data_size;
        state->output->section_maps[reloc_section_idx].file_offset = reloc_file_offset;
        state->output->section_maps[reloc_section_idx].flags = ARK_SECTION_READ;
        if (state->reloc_data) {
            if ((uint64_t)reloc_file_offset + state->reloc_data_size > state->output->size) {
                fprintf(stderr, "[KrtError] relocation data exceeds image\n");
                return ARK_LINK_ERR_FORMAT;
            }
            memcpy(state->output->data + reloc_file_offset, state->reloc_data, state->reloc_data_size);
        }
        current_file_offset += state->reloc_raw_size;
    }

    if (state->has_import_thunks) {
        size_t index = state->total_sections - 1;
        write_section_header(state->output->data, index, ".krtimp", (uint32_t)state->thunk_size, state->thunk_rva,
                             (uint32_t)ark_backend_align_up(state->thunk_size, file_alignment), current_file_offset,
                             PE_SCN_CNT_CODE | PE_SCN_MEM_EXECUTE | PE_SCN_MEM_READ);
        state->output->section_maps[index].rva = state->thunk_rva;
        state->output->section_maps[index].size = (uint32_t)state->thunk_size;
        state->output->section_maps[index].file_offset = current_file_offset;
        state->output->section_maps[index].flags = ARK_SECTION_READ | ARK_SECTION_EXEC;
        for (size_t i = 0; i < input->import_count; ++i) {
            uint8_t* thunk = state->output->data + current_file_offset + i * 16;
            int64_t displacement = (int64_t)input->imports[i].iat_rva - ((int64_t)state->thunk_rva + i * 16 + 6);
            if (displacement < INT32_MIN || displacement > INT32_MAX) {
                return ARK_LINK_ERR_FORMAT;
            }
            thunk[0] = 0xff;
            thunk[1] = 0x25;
            int32_t encoded = (int32_t)displacement;
            memcpy(thunk + 2, &encoded, sizeof(encoded));
            memset(thunk + 6, 0xcc, 10);
        }
    }
    return ARK_LINK_OK;
}

static ArkLinkResult pe_apply_relocations(PeLinkState* state) {
    ArkBackendInput* input = state->input;
    for (size_t i = 0; i < input->reloc_count; i++) {
        ArkResolverReloc* reloc = &input->relocs[i];
        if (!reloc->symbol) {
            continue;
        }
        if (reloc->section_index >= state->output->section_count) {
            fprintf(stderr, "[KrtError] relocation %zu section index %u out of range\n", i, reloc->section_index);
            return ARK_LINK_ERR_FORMAT;
        }
        uint64_t symbol_addr;
        if (reloc->symbol->import_module != NULL) {
            uint32_t import_idx = 0;
            int found = 0;
            for (size_t j = 0; j < input->import_count; j++) {
                const char* imp_sym = input->imports[j].symbol;
                if (imp_sym && reloc->symbol->name && strcmp(imp_sym, reloc->symbol->name) == 0) {
                    import_idx = (uint32_t)j;
                    found = 1;
                    break;
                }
            }
            if (!found) {
                fprintf(stderr, "[KrtError] relocation %zu import symbol not found: %s\n", i,
                        reloc->symbol->name ? reloc->symbol->name : "(null)");
                return ARK_LINK_ERR_FORMAT;
            }
            /* PE data imports use __imp_ semantics: the relocation field
             * points at the IAT slot and the loader stores the imported
             * data address in that slot. */
            symbol_addr = state->output->image_base + (input->imports[import_idx].is_function
                                                           ? state->thunk_rva + import_idx * 16
                                                           : input->imports[import_idx].iat_rva);
        } else if (reloc->symbol->defined && reloc->symbol->section_index >= state->output->section_count) {
            symbol_addr = reloc->symbol->value;
        } else {
            if (reloc->symbol->section_index >= state->output->section_count) {
                fprintf(stderr, "[KrtError] relocation %zu symbol section index %u out of range\n", i,
                        reloc->symbol->section_index);
                return ARK_LINK_ERR_FORMAT;
            }
            symbol_addr = state->output->image_base + state->output->section_maps[reloc->symbol->section_index].rva +
                          reloc->symbol->value;
        }

        size_t width = reloc->type == ARK_RELOC_ABS64 ? 8 : reloc->type == ARK_RELOC_SECTION16 ? 2 : 4;
        if (reloc->section_index >= input->section_count ||
            input->sections[reloc->section_index].kind == ARK_SECTION_BSS ||
            reloc->offset > input->sections[reloc->section_index].size ||
            width > input->sections[reloc->section_index].size - reloc->offset) {
            return ARK_LINK_ERR_FORMAT;
        }
        uint64_t file_offset = (uint64_t)state->output->section_maps[reloc->section_index].file_offset + reloc->offset;
        if (file_offset > state->output->size || width > state->output->size - file_offset) {
            return ARK_LINK_ERR_FORMAT;
        }
        uint64_t value = 0;
        if (reloc->type == ARK_RELOC_PC32) {
            uint64_t place =
                state->output->image_base + state->output->section_maps[reloc->section_index].rva + reloc->offset + 4;
            int64_t difference = (int64_t)symbol_addr - (int64_t)place;
            if ((reloc->addend > 0 && difference > INT64_MAX - reloc->addend) ||
                (reloc->addend < 0 && difference < INT64_MIN - reloc->addend)) {
                return ARK_LINK_ERR_FORMAT;
            }
            difference += reloc->addend;
            if (difference < INT32_MIN || difference > INT32_MAX) {
                return ARK_LINK_ERR_FORMAT;
            }
            value = (uint32_t)difference;
        } else {
            switch (reloc->type) {
            case ARK_RELOC_ABS64:
            case ARK_RELOC_ADDR32:
                value = symbol_addr;
                break;
            case ARK_RELOC_RVA32:
                value = symbol_addr - state->output->image_base;
                break;
            case ARK_RELOC_SECREL32:
                value = reloc->symbol->value;
                break;
            case ARK_RELOC_SECTION16:
                value = reloc->symbol->section_index + 1;
                break;
            default:
                return ARK_LINK_ERR_FORMAT;
            }
            if ((reloc->addend < 0 && value < (uint64_t)(-(reloc->addend + 1)) + 1) ||
                (reloc->addend >= 0 && value > UINT64_MAX - (uint64_t)reloc->addend)) {
                return ARK_LINK_ERR_FORMAT;
            }
            value += (uint64_t)reloc->addend;
            if ((width == 2 && value > UINT16_MAX) || (width == 4 && value > UINT32_MAX)) {
                return ARK_LINK_ERR_FORMAT;
            }
        }
        for (size_t byte = 0; byte < width; ++byte) {
            state->output->data[file_offset + byte] = (uint8_t)(value >> (8 * byte));
        }
    }
    return ARK_LINK_OK;
}

ArkLinkResult ark_backend_pe_link(ArkLinkContext* ctx, ArkBackendInput* input, ArkBackendOutput* output) {
    if (!ctx || !input || !output) {
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }
    if ((input->section_count > 0 && !input->sections) || (input->import_count > 0 && !input->imports) ||
        (input->export_count > 0 && !input->exports) || (input->reloc_count > 0 && !input->relocs)) {
        return ARK_LINK_ERR_INVALID_ARGUMENT;
    }
    for (size_t i = 0; i < input->import_count; i++) {
        if (!input->imports[i].module || !input->imports[i].symbol) {
            return ARK_LINK_ERR_INVALID_ARGUMENT;
        }
    }

    memset(output, 0, sizeof(ArkBackendOutput));

    ArkLinkResult result = pe_validate_sections(input);
    if (result != ARK_LINK_OK) {
        return result;
    }

    PeLinkState state = {0};
    state.ctx = ctx;
    state.input = input;
    state.output = output;
    result = pe_prepare_layout(&state);
    if (result == ARK_LINK_OK) {
        result = pe_build_directories(&state);
    }
    if (result == ARK_LINK_OK) {
        result = pe_write_headers(&state);
    }
    if (result == ARK_LINK_OK) {
        result = pe_write_sections(&state);
    }
    if (result == ARK_LINK_OK) {
        result = pe_apply_relocations(&state);
    }
    if (result != ARK_LINK_OK) {
        return pe_link_fail(&state, result);
    }
    pe_link_cleanup(&state);
    return ARK_LINK_OK;
}
