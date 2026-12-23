#ifndef KRT_KRO_WRITER_H
#define KRT_KRO_WRITER_H

#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>

#define KRO_MAGIC 0x004F524B
#define KRO_VERSION 2
#define KRO_ARCH_X86_64 0x8664
#define KRO_ARCH_ARM64 0xAA64

typedef enum {
    KRO_SEC_UNDEF = 0,
    KRO_SEC_TEXT = 1,
    KRO_SEC_RODATA = 2,
    KRO_SEC_DATA = 3,
    KRO_SEC_BSS = 4,
} KROSectionIndex;

#define KRO_BIND_LOCAL 0
#define KRO_BIND_GLOBAL 1
#define KRO_BIND_WEAK 2

#define KRO_SYM_NOTYPE 0
#define KRO_SYM_FUNC 1
#define KRO_SYM_OBJECT 2

#define KRO_RELOC_ABS64 1
#define KRO_RELOC_ADDR32 2
#define KRO_RELOC_PC32 3

/* AArch64 PC-relative relocations.  Values are shared with
 * ArkLink's ArkRelocationType and deliberately start at 0x40 so they do not
 * collide with the x86-64 kinds above.  ABS64 (1) is shared with x86-64. */
#define KRO_RELOC_AARCH64_ADR_PREL_PG_HI21 0x40
#define KRO_RELOC_AARCH64_ADD_ABS_LO12_NC 0x41
#define KRO_RELOC_AARCH64_LDR_ABS_LO12_NC 0x42
#define KRO_RELOC_AARCH64_CALL26 0x43
#define KRO_RELOC_AARCH64_ABS32 0x44

#pragma pack(push, 1)

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t flags;
    uint32_t entry_point;
    uint32_t text_size;
    uint32_t rodata_size;
    uint32_t data_size;
    uint32_t bss_size;
    uint32_t text_reloc_count;
    uint32_t rodata_reloc_count;
    uint32_t data_reloc_count;
    uint32_t bss_reloc_count;
    uint32_t bss_align;
    uint32_t sym_count;
    uint32_t strtab_size;
    uint32_t total_reloc_count;
    uint32_t arch;
} KROHeader;

typedef struct {
    uint32_t name_offset;
    uint32_t value;
    uint32_t size;
    uint32_t section;
    uint32_t binding;
    uint32_t type;
    uint32_t flags;
    uint32_t reserved;
} KROSymbol;

typedef struct {
    uint32_t offset;
    uint32_t sym_idx;
    uint32_t type;
    int32_t addend;
} KRORelocation;

#pragma pack(pop)

typedef struct KROWriter KROWriter;

/** @brief Create a KRO writer for arch; returns NULL on allocation failure. */
KROWriter* kro_writer_create(uint32_t arch);
/** @brief Destroy a writer and all of its buffers. */
void kro_writer_destroy(KROWriter* writer);

/** @brief Append code bytes and return the starting offset (0 on failure). */
uint32_t kro_write_code(KROWriter* writer, const void* data, uint32_t size);
/* Overwrite already-emitted code (used to patch jump targets). */
/** @brief Overwrite emitted code at offset; returns false when out of range or on invalid arguments. */
bool kro_patch_code(KROWriter* writer, uint32_t offset, const void* data, uint32_t size);
/** @brief Append data bytes and return the starting offset (0 on failure). */
uint32_t kro_write_data(KROWriter* writer, const void* data, uint32_t size);
/** @brief Append rodata bytes and return the starting offset (0 on failure). */
uint32_t kro_write_rodata(KROWriter* writer, const void* data, uint32_t size);

/** @brief Append aligned code bytes and return the starting offset (0 on failure). */
uint32_t kro_write_code_aligned(KROWriter* writer, const void* data, uint32_t size, uint32_t align);
/** @brief Append aligned data bytes and return the starting offset (0 on failure). */
uint32_t kro_write_data_aligned(KROWriter* writer, const void* data, uint32_t size, uint32_t align);

/** @brief Reserve zero-initialized BSS bytes with 2^align_log2 alignment; returns false on overflow. */
bool kro_reserve_bss(KROWriter* writer, uint32_t size, uint8_t align_log2);

/** @brief Add a defined symbol and return its index, or -1 on failure. */
int kro_add_symbol(KROWriter* writer, const char* name, uint8_t type, uint8_t bind, uint32_t sec_idx, uint64_t value);
/** @brief Add an undefined global symbol and return its index, or -1 on failure. */
int kro_add_undefined_symbol(KROWriter* writer, const char* name);
/** @brief Add an imported symbol attributed to module and return its index, or -1 on failure. */
int kro_add_import_symbol(KROWriter* writer, const char* name, const char* module);
/** @brief Return the index of the named symbol, or -1 when not found. */
int kro_find_symbol(KROWriter* writer, const char* name);
/** @brief Update a symbol value; out-of-range indices are ignored and values above 32 bits record an error. */
void kro_update_symbol_value(KROWriter* writer, int sym_idx, uint64_t value);

/** @brief Append a relocation to the section's relocation list; invalid sections record an error. */
void kro_add_reloc(KROWriter* writer, uint32_t sec_idx, uint64_t offset, uint32_t sym_idx, uint16_t type,
                   int16_t addend);

/** @brief Set the entry point offset; returns false for a NULL writer. */
bool kro_set_entry_point(KROWriter* writer, uint64_t offset);

/** @brief Return the current code offset. */
uint32_t kro_get_code_offset(KROWriter* writer);
/** @brief Return the current data offset. */
uint32_t kro_get_data_offset(KROWriter* writer);
/** @brief Return the current rodata offset. */
uint32_t kro_get_rodata_offset(KROWriter* writer);
/** @brief Rewind the code offset to a previously emitted position; returns false when out of range. */
bool kro_set_code_offset(KROWriter* writer, uint32_t offset);

/** @brief Write the KRO object to filename; returns false when errors were recorded or I/O fails. */
bool kro_write_file(KROWriter* writer, const char* filename);

#endif
