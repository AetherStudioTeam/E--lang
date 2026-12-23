#include "KroWriter.h"
#include "../Core/Utils/KrtCommon.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#define INITIAL_CAPACITY 1024
#define STRING_INITIAL_CAPACITY 256

#define DEFAULT_CODE_ALIGN 16
#define DEFAULT_DATA_ALIGN 8
#define DEFAULT_RODATA_ALIGN 8
#define DEFAULT_BSS_ALIGN 8

typedef struct {
    KRORelocation* relocs;
    uint32_t count;
    uint32_t capacity;
} RelocList;

typedef struct KROWriter {
    uint8_t* text;
    uint8_t* data;
    uint8_t* rodata;

    uint32_t text_capacity;
    uint32_t data_capacity;
    uint32_t rodata_capacity;

    uint32_t text_offset;
    uint32_t text_high_water;
    uint32_t data_offset;
    uint32_t rodata_offset;

    uint32_t bss_align;

    uint32_t bss_size;

    KROSymbol* symbols;
    uint32_t sym_capacity;
    uint32_t sym_count;

    // Slots hold one-based ordinals, never pointers into growable tables.
    uint32_t* symbol_slots;
    size_t slot_capacity;
    uint32_t indexed_count;

    RelocList text_relocs;
    RelocList data_relocs;
    RelocList rodata_relocs;
    RelocList bss_relocs;

    char* strings;
    uint32_t string_capacity;
    uint32_t string_size;

    uint64_t entry_point;
    bool has_entry;

    uint32_t flags;
    uint32_t arch;
    uint32_t error_count;
} KROWriter;

static bool allocate_writer_buffers(KROWriter* writer) {
    writer->text_capacity = INITIAL_CAPACITY;
    writer->text = (uint8_t*)KRT_MALLOC(writer->text_capacity);
    if (!writer->text) {
        return false;
    }

    writer->data_capacity = INITIAL_CAPACITY;
    writer->data = (uint8_t*)KRT_MALLOC(writer->data_capacity);
    if (!writer->data) {
        return false;
    }

    writer->rodata_capacity = INITIAL_CAPACITY;
    writer->rodata = (uint8_t*)KRT_MALLOC(writer->rodata_capacity);
    if (!writer->rodata) {
        return false;
    }

    writer->sym_capacity = 64;
    writer->symbols = (KROSymbol*)KRT_CALLOC(writer->sym_capacity, sizeof(KROSymbol));
    if (!writer->symbols) {
        return false;
    }

    writer->text_relocs.capacity = 16;
    writer->text_relocs.relocs = (KRORelocation*)KRT_CALLOC(writer->text_relocs.capacity, sizeof(KRORelocation));
    if (!writer->text_relocs.relocs) {
        return false;
    }

    writer->data_relocs.capacity = 16;
    writer->data_relocs.relocs = (KRORelocation*)KRT_CALLOC(writer->data_relocs.capacity, sizeof(KRORelocation));
    if (!writer->data_relocs.relocs) {
        return false;
    }

    writer->rodata_relocs.capacity = 16;
    writer->rodata_relocs.relocs = (KRORelocation*)KRT_CALLOC(writer->rodata_relocs.capacity, sizeof(KRORelocation));
    if (!writer->rodata_relocs.relocs) {
        return false;
    }

    writer->bss_relocs.capacity = 16;
    writer->bss_relocs.relocs = (KRORelocation*)KRT_CALLOC(writer->bss_relocs.capacity, sizeof(KRORelocation));
    if (!writer->bss_relocs.relocs) {
        return false;
    }

    writer->string_capacity = STRING_INITIAL_CAPACITY;
    writer->strings = (char*)KRT_MALLOC(writer->string_capacity);
    if (!writer->strings) {
        return false;
    }
    writer->strings[0] = '\0';
    writer->string_size = 1;

    return true;
}

KROWriter* kro_writer_create(uint32_t arch) {
    KROWriter* writer = (KROWriter*)KRT_CALLOC(1, sizeof(KROWriter));
    if (!writer) {
        return NULL;
    }

    writer->arch = arch;

    if (!allocate_writer_buffers(writer)) {
        kro_writer_destroy(writer);
        return NULL;
    }

    writer->bss_align = DEFAULT_BSS_ALIGN;

    return writer;
}

void kro_writer_destroy(KROWriter* writer) {
    if (!writer) {
        return;
    }

    KRT_FREE(writer->text);
    KRT_FREE(writer->data);
    KRT_FREE(writer->rodata);
    KRT_FREE(writer->symbols);
    KRT_FREE(writer->symbol_slots);
    KRT_FREE(writer->text_relocs.relocs);
    KRT_FREE(writer->data_relocs.relocs);
    KRT_FREE(writer->rodata_relocs.relocs);
    KRT_FREE(writer->bss_relocs.relocs);
    KRT_FREE(writer->strings);
    KRT_FREE(writer);
}

static bool ensure_capacity(uint8_t** buffer, uint32_t* capacity, uint32_t required) {
    if (required <= *capacity) {
        return true;
    }

    uint32_t new_capacity = *capacity <= UINT32_MAX / 2 ? *capacity * 2 : required;
    if (new_capacity < required) {
        new_capacity = required;
    }

    uint8_t* new_buffer = (uint8_t*)KRT_REALLOC(*buffer, new_capacity);
    if (!new_buffer) {
        return false;
    }

    *buffer = new_buffer;
    *capacity = new_capacity;
    return true;
}

uint32_t kro_write_code(KROWriter* writer, const void* data, uint32_t size) {
    if (!writer || !data || size == 0) {
        return writer ? writer->text_offset : 0;
    }

    uint32_t offset = writer->text_offset;
    if (size > UINT32_MAX - offset) {
        writer->error_count++;
        KrtError("KRO text write overflow");
        return 0;
    }
    uint32_t new_size = offset + size;

    if (!ensure_capacity(&writer->text, &writer->text_capacity, new_size)) {
        writer->error_count++;
        KrtError("KRO text buffer allocation failed");
        return 0;
    }

    memcpy(writer->text + offset, data, size);
    writer->text_offset = new_size;
    if (new_size > writer->text_high_water) {
        writer->text_high_water = new_size;
    }
    return offset;
}

uint32_t kro_write_data(KROWriter* writer, const void* data, uint32_t size) {
    if (!writer || !data || size == 0) {
        return writer ? writer->data_offset : 0;
    }

    uint32_t offset = writer->data_offset;
    if (size > UINT32_MAX - offset) {
        writer->error_count++;
        KrtError("KRO data write overflow");
        return 0;
    }
    uint32_t new_size = offset + size;

    if (!ensure_capacity(&writer->data, &writer->data_capacity, new_size)) {
        writer->error_count++;
        KrtError("KRO data buffer allocation failed");
        return 0;
    }

    memcpy(writer->data + offset, data, size);
    writer->data_offset = new_size;
    return offset;
}

uint32_t kro_write_rodata(KROWriter* writer, const void* data, uint32_t size) {
    if (!writer || !data || size == 0) {
        return writer ? writer->rodata_offset : 0;
    }

    uint32_t offset = writer->rodata_offset;
    if (size > UINT32_MAX - offset) {
        writer->error_count++;
        KrtError("KRO rodata write overflow");
        return 0;
    }
    uint32_t new_size = offset + size;

    if (!ensure_capacity(&writer->rodata, &writer->rodata_capacity, new_size)) {
        writer->error_count++;
        KrtError("KRO rodata buffer allocation failed");
        return 0;
    }

    memcpy(writer->rodata + offset, data, size);
    writer->rodata_offset = new_size;
    return offset;
}

static bool align_offset(uint32_t value, uint32_t alignment, uint32_t* result) {
    if (!alignment || (alignment & (alignment - 1)) || value > UINT32_MAX - (alignment - 1)) {
        return false;
    }
    *result = (value + alignment - 1) & ~(alignment - 1);
    return true;
}

bool KrtPatchCode(KROWriter* writer, uint32_t offset, const void* data, uint32_t size) {
    if (!writer || !data || size == 0 || size > writer->text_offset || offset > writer->text_offset - size) {
        return false;
    }
    memcpy(writer->text + offset, data, size);
    return true;
}

uint32_t kro_write_code_aligned(KROWriter* writer, const void* data, uint32_t size, uint32_t align) {
    if (!writer) {
        return 0;
    }
    if (!data || !size) {
        writer->error_count++;
        KrtError("KRO aligned code write requires data and size");
        return 0;
    }
    uint32_t aligned;
    if (!align_offset(writer->text_offset, align, &aligned)) {
        writer->error_count++;
        KrtError("KRO aligned code write has invalid alignment: %u", align);
        return 0;
    }
    if (size > UINT32_MAX - aligned) {
        writer->error_count++;
        KrtError("KRO aligned code write overflow");
        return 0;
    }
    if (!ensure_capacity(&writer->text, &writer->text_capacity, aligned + size)) {
        writer->error_count++;
        KrtError("KRO text buffer allocation failed");
        return 0;
    }
    memset(writer->text + writer->text_offset, 0x90, aligned - writer->text_offset);
    writer->text_offset = aligned;
    return kro_write_code(writer, data, size);
}

uint32_t kro_write_data_aligned(KROWriter* writer, const void* data, uint32_t size, uint32_t align) {
    if (!writer) {
        return 0;
    }
    if (!data || !size) {
        writer->error_count++;
        KrtError("KRO aligned data write requires data and size");
        return 0;
    }
    uint32_t aligned;
    if (!align_offset(writer->data_offset, align, &aligned)) {
        writer->error_count++;
        KrtError("KRO aligned data write has invalid alignment: %u", align);
        return 0;
    }
    if (size > UINT32_MAX - aligned) {
        writer->error_count++;
        KrtError("KRO aligned data write overflow");
        return 0;
    }
    if (!ensure_capacity(&writer->data, &writer->data_capacity, aligned + size)) {
        writer->error_count++;
        KrtError("KRO data buffer allocation failed");
        return 0;
    }
    memset(writer->data + writer->data_offset, 0, aligned - writer->data_offset);
    writer->data_offset = aligned;
    return kro_write_data(writer, data, size);
}

static int64_t add_string(KROWriter* writer, const char* str) {
    if (!writer || !str) {
        return -1;
    }

    size_t length = strlen(str);
    if (length >= UINT32_MAX - writer->string_size) {
        return -1;
    }
    uint32_t len = (uint32_t)length + 1;
    uint32_t new_size = writer->string_size + len;

    if (new_size > writer->string_capacity) {
        uint32_t new_capacity = writer->string_capacity;
        while (new_capacity < new_size) {
            if (new_capacity > UINT32_MAX / 2) {
                new_capacity = new_size;
                break;
            }
            new_capacity *= 2;
        }

        char* new_strings = (char*)KRT_REALLOC(writer->strings, new_capacity);
        if (!new_strings) {
            writer->error_count++;
            KrtError("KRO string table allocation failed");
            return -1;
        }

        writer->strings = new_strings;
        writer->string_capacity = new_capacity;
    }

    uint32_t offset = writer->string_size;
    memcpy(writer->strings + offset, str, len);
    writer->string_size = new_size;

    return (int64_t)offset;
}

static int append_symbol(KROWriter* writer, const char* name, uint8_t type, uint8_t bind, uint32_t sec_idx,
                         uint64_t value, const char* module) {
    if (!writer || !name) {
        return -1;
    }
    if (value > UINT32_MAX) {
        writer->error_count++;
        KrtError("KRO symbol value exceeds 32 bits: %s", name);
        return -1;
    }
    if (writer->sym_count >= INT_MAX) {
        writer->error_count++;
        return -1;
    }
    if (writer->sym_count >= writer->sym_capacity) {
        uint32_t capacity = writer->sym_capacity <= INT_MAX / 2 ? 2 * writer->sym_capacity : INT_MAX;
        if (sizeof(KROSymbol) > SIZE_MAX / capacity) {
            writer->error_count++;
            return -1;
        }
        KROSymbol* symbols = (KROSymbol*)KRT_REALLOC(writer->symbols, capacity * sizeof(KROSymbol));
        if (!symbols) {
            writer->error_count++;
            return -1;
        }
        writer->symbols = symbols;
        writer->sym_capacity = capacity;
    }
    uint32_t previous_size = writer->string_size;
    int64_t name_offset = add_string(writer, name);
    int64_t module_offset = module && name_offset >= 0 ? add_string(writer, module) : 0;
    if (name_offset < 0 || module_offset < 0) {
        writer->string_size = previous_size;
        writer->error_count++;
        return -1;
    }

    uint32_t index = writer->sym_count++;
    KROSymbol* sym = &writer->symbols[index];
    memset(sym, 0, sizeof(KROSymbol));
    sym->name_offset = (uint32_t)name_offset;
    sym->binding = bind;
    sym->section = sec_idx;
    sym->value = (uint32_t)value;
    sym->type = type;
    sym->flags = (uint32_t)module_offset;
    return (int)index;
}

int kro_add_symbol(KROWriter* writer, const char* name, uint8_t type, uint8_t bind, uint32_t sec_idx, uint64_t value) {
    return append_symbol(writer, name, type, bind, sec_idx, value, NULL);
}

int kro_add_undefined_symbol(KROWriter* writer, const char* name) {
    return kro_add_symbol(writer, name, KRO_SYM_NOTYPE, KRO_BIND_GLOBAL, 0, 0);
}

int kro_add_import_symbol(KROWriter* writer, const char* name, const char* module) {
    return module ? append_symbol(writer, name, KRO_SYM_NOTYPE, KRO_BIND_GLOBAL, 0, 0, module) : -1;
}

static size_t symbol_slot(const KROWriter* writer, const char* name) {
    uint32_t hash = 2166136261u;
    for (const unsigned char* p = (const unsigned char*)name; *p; ++p) {
        hash = (hash ^ *p) * 16777619u;
    }
    size_t mask = writer->slot_capacity - 1;
    size_t slot = hash & mask;
    while (writer->symbol_slots[slot]) {
        uint32_t index = writer->symbol_slots[slot] - 1;
        if (!strcmp(writer->strings + writer->symbols[index].name_offset, name)) {
            break;
        }
        slot = (slot + 1) & mask;
    }
    return slot;
}

// Index only symbols appended since the last query. Insertion order and the
// first definition of a duplicate name must agree with the serialized table.
static bool sync_symbol_index(KROWriter* writer) {
    size_t capacity = writer->slot_capacity ? writer->slot_capacity : 128;
    while (writer->sym_count > capacity - capacity / 4) {
        if (capacity > SIZE_MAX / 2 / sizeof(uint32_t)) {
            return false;
        }
        capacity *= 2;
    }
    if (writer->slot_capacity != capacity) {
        uint32_t* slots = (uint32_t*)KRT_CALLOC(capacity, sizeof(uint32_t));
        if (!slots) {
            return false;
        }
        KRT_FREE(writer->symbol_slots);
        writer->symbol_slots = slots;
        writer->slot_capacity = capacity;
        writer->indexed_count = 0;
    }
    while (writer->indexed_count < writer->sym_count) {
        uint32_t index = writer->indexed_count++;
        size_t slot = symbol_slot(writer, writer->strings + writer->symbols[index].name_offset);
        if (!writer->symbol_slots[slot]) {
            writer->symbol_slots[slot] = index + 1;
        }
    }
    return true;
}

int kro_find_symbol(KROWriter* writer, const char* name) {
    if (!writer || !name) {
        return -1;
    }
    if (writer->sym_count >= 32 && sync_symbol_index(writer)) {
        return (int)writer->symbol_slots[symbol_slot(writer, name)] - 1;
    }
    // Very small modules and allocation failures share the complete fallback.
    for (uint32_t i = 0; i < writer->sym_count; i++) {
        if (!strcmp(writer->strings + writer->symbols[i].name_offset, name)) {
            return (int)i;
        }
    }
    return -1;
}

void kro_update_symbol_value(KROWriter* writer, int sym_idx, uint64_t value) {
    if (!writer || sym_idx < 0 || sym_idx >= (int)writer->sym_count) {
        return;
    }
    if (value > UINT32_MAX) {
        writer->error_count++;
        KrtError("KRO symbol value exceeds 32 bits (symbol %d)", sym_idx);
        return;
    }
    writer->symbols[sym_idx].value = (uint32_t)value;
}

static bool add_reloc_to_list(RelocList* list, const KRORelocation* reloc) {
    if (list->count >= list->capacity) {
        uint32_t new_capacity = list->capacity <= UINT32_MAX / 2 ? list->capacity * 2 : list->count + 1;
        if (new_capacity < 16) {
            new_capacity = 16;
        }
        KRORelocation* new_relocs = (KRORelocation*)KRT_REALLOC(list->relocs, new_capacity * sizeof(KRORelocation));
        if (!new_relocs) {
            return false;
        }

        list->relocs = new_relocs;
        list->capacity = new_capacity;
    }

    list->relocs[list->count++] = *reloc;
    return true;
}

void kro_add_reloc(KROWriter* writer, uint32_t sec_idx, uint64_t offset, uint32_t sym_idx, uint16_t type,
                   int16_t addend) {
    if (!writer) {
        return;
    }
    if (offset > UINT32_MAX) {
        writer->error_count++;
        KrtError("KRO relocation offset exceeds 32 bits");
        return;
    }
    if (sym_idx >= writer->sym_count) {
        writer->error_count++;
        KrtError("KRO relocation symbol index out of range: %u", sym_idx);
        return;
    }

    KRORelocation reloc = {
        .offset = (uint32_t)offset,
        .sym_idx = sym_idx,
        .type = type,
        .addend = addend,
    };

    RelocList* list = NULL;
    switch (sec_idx) {
    case KRO_SEC_TEXT:
        list = &writer->text_relocs;
        break;
    case KRO_SEC_DATA:
        list = &writer->data_relocs;
        break;
    case KRO_SEC_RODATA:
        list = &writer->rodata_relocs;
        break;
    case KRO_SEC_BSS:
        list = &writer->bss_relocs;
        break;
    default:
        writer->error_count++;
        KrtError("Unknown relocation section index: %u", sec_idx);
        return;
    }

    if (!add_reloc_to_list(list, &reloc)) {
        writer->error_count++;
        KrtError("Failed to record relocation for section %u", sec_idx);
    }
}

bool kro_set_entry_point(KROWriter* writer, uint64_t offset) {
    if (!writer) {
        return false;
    }
    writer->entry_point = offset;
    writer->has_entry = true;
    return true;
}

bool kro_reserve_bss(KROWriter* writer, uint32_t size, uint8_t align_log2) {
    if (!writer) {
        return false;
    }
    if (align_log2 >= 32) {
        return false;
    }
    uint32_t alignment = (uint32_t)1 << align_log2, offset;
    if (!align_offset(writer->bss_size, alignment, &offset) || size > UINT32_MAX - offset) {
        return false;
    }
    writer->bss_size = offset + size;
    if (alignment > writer->bss_align) {
        writer->bss_align = alignment;
    }
    return true;
}

uint32_t kro_get_code_offset(KROWriter* writer) {
    return writer ? writer->text_offset : 0;
}

uint32_t kro_get_data_offset(KROWriter* writer) {
    return writer ? writer->data_offset : 0;
}

uint32_t kro_get_rodata_offset(KROWriter* writer) {
    return writer ? writer->rodata_offset : 0;
}

bool kro_set_code_offset(KROWriter* writer, uint32_t offset) {
    if (!writer) {
        return false;
    }
    if (offset > writer->text_high_water) {
        writer->error_count++;
        KrtError("KRO code offset out of range: %u > %u", offset, writer->text_high_water);
        return false;
    }
    writer->text_offset = offset;
    return true;
}

bool kro_write_file(KROWriter* writer, const char* filename) {
    if (!writer || !filename) {
        return false;
    }
    if (writer->error_count > 0) {
        KrtError("KRO writer reported %u error(s); not writing %s", writer->error_count, filename);
        return false;
    }

    FILE* fp = fopen(filename, "wb");
    if (!fp) {
        return false;
    }
    uint32_t total_reloc_count =
        writer->text_relocs.count + writer->rodata_relocs.count + writer->data_relocs.count + writer->bss_relocs.count;
    KROHeader header;
    memset(&header, 0, sizeof(header));
    header.magic = KRO_MAGIC;
    header.version = KRO_VERSION;
    header.flags = writer->flags;
    header.entry_point = writer->has_entry ? (uint32_t)writer->entry_point : 0;
    if (writer->has_entry && writer->entry_point > UINT32_MAX) {
        writer->error_count++;
        KrtError("KRO entry point exceeds 32 bits");
        fclose(fp);
        return false;
    }
    header.text_size = writer->text_offset;
    header.rodata_size = writer->rodata_offset;
    header.data_size = writer->data_offset;
    header.bss_size = writer->bss_size;
    header.text_reloc_count = writer->text_relocs.count;
    header.rodata_reloc_count = writer->rodata_relocs.count;
    header.data_reloc_count = writer->data_relocs.count;
    header.bss_reloc_count = writer->bss_relocs.count;
    header.bss_align = writer->bss_align;
    header.sym_count = writer->sym_count;
    header.strtab_size = writer->string_size;
    header.total_reloc_count = total_reloc_count;
    header.arch = writer->arch;

    if (fwrite(&header, sizeof(header), 1, fp) != 1) {
        fclose(fp);
        return false;
    }

    if (writer->text_offset > 0) {
        if (fwrite(writer->text, 1, writer->text_offset, fp) != writer->text_offset) {
            fclose(fp);
            return false;
        }
    }

    if (writer->rodata_offset > 0) {
        if (fwrite(writer->rodata, 1, writer->rodata_offset, fp) != writer->rodata_offset) {
            fclose(fp);
            return false;
        }
    }

    if (writer->data_offset > 0) {
        if (fwrite(writer->data, 1, writer->data_offset, fp) != writer->data_offset) {
            fclose(fp);
            return false;
        }
    }

    if (writer->sym_count > 0) {
        if (fwrite(writer->symbols, sizeof(KROSymbol), writer->sym_count, fp) != writer->sym_count) {
            fclose(fp);
            return false;
        }
    }

    if (writer->text_relocs.count > 0) {
        if (fwrite(writer->text_relocs.relocs, sizeof(KRORelocation), writer->text_relocs.count, fp) !=
            writer->text_relocs.count) {
            fclose(fp);
            return false;
        }
    }
    if (writer->rodata_relocs.count > 0) {
        if (fwrite(writer->rodata_relocs.relocs, sizeof(KRORelocation), writer->rodata_relocs.count, fp) !=
            writer->rodata_relocs.count) {
            fclose(fp);
            return false;
        }
    }
    if (writer->data_relocs.count > 0) {
        if (fwrite(writer->data_relocs.relocs, sizeof(KRORelocation), writer->data_relocs.count, fp) !=
            writer->data_relocs.count) {
            fclose(fp);
            return false;
        }
    }
    if (writer->bss_relocs.count > 0) {
        if (fwrite(writer->bss_relocs.relocs, sizeof(KRORelocation), writer->bss_relocs.count, fp) !=
            writer->bss_relocs.count) {
            fclose(fp);
            return false;
        }
    }

    if (writer->string_size > 1) {
        if (fwrite(writer->strings, 1, writer->string_size, fp) != writer->string_size) {
            fclose(fp);
            return false;
        }
    }

    if (fclose(fp) != 0) {
        KrtError("Failed to flush object file: %s", filename);
        return false;
    }
    return true;
}
