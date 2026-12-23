#ifndef ARKLINK_LOADER_H
#define ARKLINK_LOADER_H

#include "Context.h"

struct ArkArchive;
typedef struct ArkArchive ArkArchive;

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ArkLoaderDiagnostics {
    const char* file;
    uint32_t line;
    ArkLinkResult code;
    const char* message;
} ArkLoaderDiagnostics;

typedef struct ArkLoaderOptions {
    int enable_strict_checks;
} ArkLoaderOptions;

typedef enum ArkSymbolBinding {
    ARK_BIND_LOCAL,
    ARK_BIND_GLOBAL,
    ARK_BIND_WEAK,
} ArkSymbolBinding;

typedef enum ArkSymbolVisibility {
    ARK_VISIBILITY_DEFAULT,
    ARK_VISIBILITY_HIDDEN,
} ArkSymbolVisibility;

typedef enum ArkSymbolType {
    ARK_SYM_NOTYPE,
    ARK_SYM_FUNC,
    ARK_SYM_OBJECT,
    ARK_SYM_COMMON,
} ArkSymbolType;

typedef enum ArkRelocationType {
    ARK_RELOC_ABS64 = 1,
    ARK_RELOC_ADDR32 = 2,
    ARK_RELOC_PC32 = 3,
    ARK_RELOC_GOTPC32 = 4,
    ARK_RELOC_SECREL32 = 5,
    ARK_RELOC_RVA32 = 6,
    ARK_RELOC_SECTION16 = 7,
    /* AArch64 PC-relative kinds (shared values with the KRO writer) */
    ARK_RELOC_AARCH64_ADR_PREL_PG_HI21 = 0x40,
    ARK_RELOC_AARCH64_ADD_ABS_LO12_NC = 0x41,
    ARK_RELOC_AARCH64_LDR_ABS_LO12_NC = 0x42,
    ARK_RELOC_AARCH64_CALL26 = 0x43,
    ARK_RELOC_AARCH64_ABS32 = 0x44,
} ArkRelocationType;

#define ARK_SECTION_READ 0x01
#define ARK_SECTION_WRITE 0x02
#define ARK_SECTION_EXEC 0x04

typedef enum ArkSectionKind {
    ARK_SECTION_UNKNOWN = 0,
    ARK_SECTION_CODE = 1,
    ARK_SECTION_DATA = 2,
    ARK_SECTION_RODATA = 3,
    ARK_SECTION_BSS = 4,
    ARK_SECTION_TDATA = 5,
    ARK_SECTION_TBSS = 6,
} ArkSectionKind;

typedef struct ArkSectionRange {
    uint32_t section_index;
    uint32_t offset;
    uint32_t size;
} ArkSectionRange;

typedef struct ArkRelocationDesc {
    uint64_t offset;
    uint32_t sym_idx;
    uint32_t section_index;
    uint16_t type;
    int64_t addend;
} ArkRelocationDesc;

typedef struct ArkSymbolDesc {
    const char* name;
    uint64_t value;
    uint32_t size;
    uint16_t section_index;
    uint8_t type;
    uint8_t binding;
    uint8_t visibility;
    /* Symbol has an absolute value rather than a section-relative one. */
    uint8_t is_absolute;
    /* Defined symbol whose section was not loaded; kept for symbol indices. */
    uint8_t discarded;
    const char* import_module;
    /* Nonzero for a tentative definition. value is zero, size is storage
     * required, and section allocation is deferred until all units merge. */
    uint32_t common_alignment;
} ArkSymbolDesc;

typedef struct ArkLinkSectionDesc {
    ArkSectionBuffer buffer;
    const char* name;
    uint32_t id;
} ArkLinkSectionDesc;

typedef struct ArkLinkRelocList {
    ArkRelocationDesc* relocs;
    size_t count;
} ArkLinkRelocList;

struct ArkSectionBuffer;

typedef struct ArkLinkSection {
    char name[128];
    const uint8_t* data;
    size_t size;
    size_t alignment;
    uint32_t flags;
    ArkSectionKind kind;

    ArkRelocationDesc* relocs;
    size_t reloc_count;
    size_t reloc_capacity;

    struct ArkSectionBuffer* buffer;
} ArkLinkSection;

typedef struct ArkSectionDesc {
    const char* name;
    const uint8_t* data;
    size_t size;
    size_t alignment;
    uint32_t flags;
} ArkSectionDesc;

typedef struct ArkLinkUnit {
    const char* path;
    ArkLinkSection* sections;
    size_t section_count;
    ArkSymbolDesc* symbols;
    size_t symbol_count;
    ArkLinkRelocList relocations;
    uint64_t entry_point;
    uint32_t arch;

    uint8_t* file_data;
    size_t file_size;
    /* Internal origin tag; KRO serialization is unchanged. */
    uint8_t native_object;
} ArkLinkUnit;

/** @brief Create a link unit for path, or return NULL on allocation failure. */
ArkLinkUnit* ark_link_unit_create(const char* path);
/** @brief Release a link unit and its owned storage, accepting NULL. */
void ark_link_unit_destroy(ArkLinkUnit* unit);
/** @brief Append a section described by desc, or return NULL on failure. */
ArkLinkSection* ark_link_unit_add_section(ArkLinkUnit* unit, const ArkSectionDesc* desc);
/** @brief Append a symbol to unit and report success. */
int ark_link_unit_add_symbol(ArkLinkUnit* unit, const ArkSymbolDesc* desc);

/** @brief Create an owned section descriptor for the supplied bytes. */
ArkLinkSection* ark_link_section_create(const char* name, const uint8_t* data, size_t size);
/** @brief Append a relocation to section and report success. */
int ark_link_section_add_reloc(ArkLinkSection* section, const ArkRelocationDesc* desc);

/** @brief Load a KRO file into a caller-owned unit and return the load status. */
ArkLinkResult ark_link_load_kro(const char* path, ArkLinkUnit** unit);
/** @brief Load a COFF file into a caller-owned unit and return the load status. */
ArkLinkResult ark_link_load_coff(const char* path, ArkLinkUnit** unit);
/** @brief Load an ELF file into a caller-owned unit and return the load status. */
ArkLinkResult ark_link_load_elf(const char* path, ArkLinkUnit** unit);

/** @brief Append a relocation to unit and report success. */
int ark_link_unit_add_reloc(ArkLinkUnit* unit, const ArkRelocationDesc* desc);

/** @brief Detect and load an object into out_unit, reporting failures through diag. */
ArkLinkResult ark_loader_load_unit(ArkLinkContext* ctx, const char* path, const ArkLoaderOptions* opts,
                                   ArkLinkUnit** out_unit, ArkLoaderDiagnostics* diag);

#ifdef __cplusplus
}
#endif

#endif
