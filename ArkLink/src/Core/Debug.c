#include "ArkLink/Debug.h"
#include "ArkLink/ElfFormat.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const uint8_t* data;
    size_t size, position;
    int ok;
} Reader;
typedef struct {
    const uint8_t* data;
    uint32_t size;
} Text;
typedef struct {
    Text name;
    uint32_t offset, type;
} Field;
typedef struct {
    uint32_t id, kind, size, encoding, element, count;
    Text name;
    Field* fields;
    uint32_t field_count;
} Type;
typedef struct {
    uint32_t parameter, type;
    int32_t displacement;
    Text name;
} Variable;
typedef struct {
    uint32_t offset, size, file, line, column, result;
    Text name;
    Variable* variables;
    uint32_t variable_count;
} Function;
typedef struct {
    uint32_t offset, file, line, column;
} Line;
typedef struct {
    Text* files;
    Type* types;
    Function* functions;
    Line* lines;
    uint32_t file_count, type_count, function_count, line_count;
    uint64_t address;
    size_t code_size;
} DebugUnit;
typedef struct {
    ArkBuffer* buffer;
    int ok;
} Writer;
typedef struct {
    size_t offset;
    uint32_t type;
} TypeReference;

static int bounded(size_t offset, size_t size, size_t total) {
    return offset <= total && size <= total - offset;
}
static uint32_t read_word(Reader* r) {
    if (!r->ok || !bounded(r->position, 4, r->size)) {
        r->ok = 0;
        return 0;
    }
    const uint8_t* p = r->data + r->position;
    r->position += 4;
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static Text read_text(Reader* r) {
    Text t = {0};
    t.size = read_word(r);
    if (!r->ok || !bounded(r->position, t.size, r->size)) {
        r->ok = 0;
        return t;
    }
    t.data = r->data + r->position;
    r->position += t.size;
    if (memchr(t.data, 0, t.size)) {
        r->ok = 0;
    }
    return t;
}
static void write_bytes(Writer* w, const void* p, size_t n) {
    if (w->ok && ark_buffer_append(w->buffer, p, n) == SIZE_MAX) {
        w->ok = 0;
    }
}
static void write_number(Writer* w, uint64_t n, unsigned width) {
    uint8_t p[8];
    for (unsigned i = 0; i < width; i++) {
        p[i] = (uint8_t)(n >> (8 * i));
    }
    write_bytes(w, p, width);
}
static void patch_word(Writer* w, size_t offset, uint32_t value) {
    if (!w->ok || !bounded(offset, 4, w->buffer->size)) {
        w->ok = 0;
        return;
    }
    for (unsigned i = 0; i < 4; i++) {
        w->buffer->data[offset + i] = (uint8_t)(value >> (8 * i));
    }
}
static void write_unsigned(Writer* w, uint64_t n) {
    do {
        uint8_t byte = (uint8_t)(n & 127);
        n >>= 7;
        if (n) {
            byte |= 128;
        }
        write_number(w, byte, 1);
    } while (n);
}
static void write_signed(Writer* w, int64_t n) {
    int more = 1;
    while (more) {
        uint8_t byte = (uint8_t)(n & 127);
        n >>= 7;
        more = !((n == 0 && !(byte & 64)) || (n == -1 && (byte & 64)));
        if (more) {
            byte |= 128;
        }
        write_number(w, byte, 1);
    }
}
static void write_text(Writer* w, Text t) {
    write_bytes(w, t.data, t.size);
    write_number(w, 0, 1);
}
static void write_string(Writer* w, const char* s) {
    write_bytes(w, s, strlen(s) + 1);
}
static void unit_destroy(DebugUnit* u) {
    if (u->types) {
        for (uint32_t i = 0; i < u->type_count; i++) {
            free(u->types[i].fields);
        }
    }
    if (u->functions) {
        for (uint32_t i = 0; i < u->function_count; i++) {
            free(u->functions[i].variables);
        }
    }
    free(u->files);
    free(u->types);
    free(u->functions);
    free(u->lines);
    memset(u, 0, sizeof(*u));
}
static int unit_read(DebugUnit* u, const uint8_t* data, size_t size, size_t code_size, uint64_t address) {
    Reader r = {data, size, 0, 1};
    if (size < 32 || memcmp(data, "KRTDBG3", 8) != 0) {
        return 0;
    }
    r.position = 8;
    if (read_word(&r) != 3) {
        return 0;
    }
    u->file_count = read_word(&r);
    u->type_count = read_word(&r);
    u->function_count = read_word(&r);
    u->line_count = read_word(&r);
    if (read_word(&r) != size || u->file_count > (size - 32) / 4 || u->type_count > (size - 32) / 32 ||
        u->function_count > (size - 32) / 36 || u->line_count > (size - 32) / 16) {
        return 0;
    }
    u->files = calloc(u->file_count ? u->file_count : 1, sizeof(*u->files));
    u->types = calloc(u->type_count ? u->type_count : 1, sizeof(*u->types));
    u->functions = calloc(u->function_count ? u->function_count : 1, sizeof(*u->functions));
    u->lines = calloc(u->line_count ? u->line_count : 1, sizeof(*u->lines));
    if (!u->files || !u->types || !u->functions || !u->lines) {
        return -1;
    }
    u->address = address;
    u->code_size = code_size;
    for (uint32_t i = 0; i < u->file_count && r.ok; i++) {
        u->files[i] = read_text(&r);
        if (!u->files[i].size) {
            r.ok = 0;
        }
    }
    for (uint32_t i = 0; i < u->type_count && r.ok; i++) {
        Type* t = &u->types[i];
        t->id = read_word(&r);
        t->kind = read_word(&r);
        t->size = read_word(&r);
        t->encoding = read_word(&r);
        t->element = read_word(&r);
        t->count = read_word(&r);
        t->name = read_text(&r);
        t->field_count = read_word(&r);
        if (t->id != i + 1 || t->kind < 1 || t->kind > 4 || t->element > u->type_count ||
            (t->kind == 4 && !t->element) || t->field_count > (r.size - r.position) / 12) {
            r.ok = 0;
            break;
        }
        t->fields = calloc(t->field_count ? t->field_count : 1, sizeof(*t->fields));
        if (!t->fields) {
            return -1;
        }
        for (uint32_t j = 0; j < t->field_count && r.ok; j++) {
            Field* f = &t->fields[j];
            f->name = read_text(&r);
            f->offset = read_word(&r);
            f->type = read_word(&r);
            if (!f->type || f->type > u->type_count || f->offset > t->size) {
                r.ok = 0;
            }
        }
    }
    for (uint32_t i = 0; i < u->function_count && r.ok; i++) {
        Function* f = &u->functions[i];
        f->offset = read_word(&r);
        f->size = read_word(&r);
        f->file = read_word(&r);
        f->line = read_word(&r);
        f->column = read_word(&r);
        f->result = read_word(&r);
        f->name = read_text(&r);
        uint32_t params = read_word(&r), locals = read_word(&r);
        if (!r.ok || !bounded(f->offset, f->size, code_size) || f->file >= u->file_count || f->result > u->type_count ||
            params > UINT32_MAX - locals || params + locals > (r.size - r.position) / 16) {
            r.ok = 0;
            break;
        }
        f->variable_count = params + locals;
        f->variables = calloc(f->variable_count ? f->variable_count : 1, sizeof(*f->variables));
        if (!f->variables) {
            return -1;
        }
        uint32_t observed = 0;
        for (uint32_t j = 0; j < f->variable_count && r.ok; j++) {
            Variable* v = &f->variables[j];
            v->parameter = read_word(&r);
            v->displacement = (int32_t)read_word(&r);
            v->type = read_word(&r);
            v->name = read_text(&r);
            if (v->parameter > 1 || !v->type || v->type > u->type_count) {
                r.ok = 0;
            }
            observed += v->parameter;
        }
        if (observed != params) {
            r.ok = 0;
        }
    }
    for (uint32_t i = 0; i < u->line_count && r.ok; i++) {
        Line* l = &u->lines[i];
        l->offset = read_word(&r);
        l->file = read_word(&r);
        l->line = read_word(&r);
        l->column = read_word(&r);
        if (l->offset >= code_size || l->file >= u->file_count || !l->line) {
            r.ok = 0;
        }
    }
    return r.ok && r.position == size;
}

/* DWARF 4 attributes/forms. Numeric encodings keep this independent of a
 * platform's optional libdwarf development package. */
static void abbreviation(Writer* w, unsigned code, unsigned tag, unsigned children, const unsigned* pairs,
                         size_t count) {
    write_unsigned(w, code);
    write_unsigned(w, tag);
    write_number(w, children, 1);
    for (size_t i = 0; i < count; i++) {
        write_unsigned(w, pairs[i]);
    }
    write_unsigned(w, 0);
    write_unsigned(w, 0);
}
static void make_abbreviations(Writer* w) {
    const unsigned cu[] = {0x25, 0x08, 0x13, 0x05, 0x03, 0x08, 0x10, 0x17, 0x11, 0x01, 0x12, 0x07};
    const unsigned base[] = {0x03, 0x08, 0x0b, 0x06, 0x3e, 0x0b};
    const unsigned pointer[] = {0x0b, 0x0b, 0x49, 0x13};
    const unsigned structure[] = {0x03, 0x08, 0x0b, 0x06};
    const unsigned member[] = {0x03, 0x08, 0x49, 0x13, 0x38, 0x06};
    const unsigned array[] = {0x49, 0x13, 0x0b, 0x06};
    const unsigned subrange[] = {0x37, 0x06};
    const unsigned function[] = {0x03, 0x08, 0x11, 0x01, 0x12, 0x07, 0x3a, 0x0f, 0x3b,
                                 0x0f, 0x39, 0x0f, 0x49, 0x13, 0x40, 0x18, 0x3f, 0x0c};
    const unsigned opaque_pointer[] = {0x0b, 0x0b};
    const unsigned variable[] = {0x03, 0x08, 0x49, 0x13, 0x02, 0x18};
    const unsigned void_function[] = {0x03, 0x08, 0x11, 0x01, 0x12, 0x07, 0x3a, 0x0f,
                                      0x3b, 0x0f, 0x39, 0x0f, 0x40, 0x18, 0x3f, 0x0c};
    abbreviation(w, 1, 0x11, 1, cu, sizeof(cu) / sizeof(*cu));
    abbreviation(w, 2, 0x24, 0, base, sizeof(base) / sizeof(*base));
    abbreviation(w, 3, 0x0f, 0, pointer, sizeof(pointer) / sizeof(*pointer));
    abbreviation(w, 4, 0x13, 1, structure, sizeof(structure) / sizeof(*structure));
    abbreviation(w, 5, 0x0d, 0, member, sizeof(member) / sizeof(*member));
    abbreviation(w, 6, 0x01, 1, array, sizeof(array) / sizeof(*array));
    abbreviation(w, 7, 0x21, 0, subrange, sizeof(subrange) / sizeof(*subrange));
    abbreviation(w, 8, 0x2e, 1, function, sizeof(function) / sizeof(*function));
    abbreviation(w, 9, 0x0f, 0, opaque_pointer, sizeof(opaque_pointer) / sizeof(*opaque_pointer));
    abbreviation(w, 10, 0x05, 0, variable, sizeof(variable) / sizeof(*variable));
    abbreviation(w, 11, 0x34, 0, variable, sizeof(variable) / sizeof(*variable));
    abbreviation(w, 12, 0x2e, 1, void_function, sizeof(void_function) / sizeof(*void_function));
    write_unsigned(w, 0);
}
static int line_compare(const void* left, const void* right) {
    const Line* a = left;
    const Line* b = right;
    return a->offset < b->offset   ? -1
           : a->offset > b->offset ? 1
           : a->file < b->file     ? -1
           : a->file > b->file     ? 1
           : a->line < b->line     ? -1
           : a->line > b->line     ? 1
                                   : 0;
}
static void make_lines(Writer* w, DebugUnit* u) {
    size_t start = w->buffer->size;
    write_number(w, 0, 4);
    write_number(w, 4, 2);
    size_t header_size = w->buffer->size;
    write_number(w, 0, 4);
    size_t header = w->buffer->size;
    write_number(w, 1, 1);
    write_number(w, 1, 1);
    write_number(w, 1, 1);
    write_number(w, (uint8_t)-5, 1);
    write_number(w, 14, 1);
    write_number(w, 13, 1);
    static const uint8_t operands[] = {0, 1, 1, 1, 1, 0, 0, 0, 1, 0, 0, 1};
    write_bytes(w, operands, sizeof(operands));
    write_number(w, 0, 1);
    for (uint32_t i = 0; i < u->file_count; i++) {
        write_text(w, u->files[i]);
        write_unsigned(w, 0);
        write_unsigned(w, 0);
        write_unsigned(w, 0);
    }
    write_number(w, 0, 1);
    patch_word(w, header_size, (uint32_t)(w->buffer->size - header));
    qsort(u->lines, u->line_count, sizeof(*u->lines), line_compare);
    int64_t previous_line = 1;
    for (uint32_t i = 0; i < u->line_count; i++) {
        Line* l = &u->lines[i];
        write_number(w, 0, 1);
        write_unsigned(w, 9);
        write_number(w, 2, 1);
        write_number(w, u->address + l->offset, 8);
        write_number(w, 4, 1);
        write_unsigned(w, l->file + 1);
        write_number(w, 3, 1);
        write_signed(w, (int64_t)l->line - previous_line);
        previous_line = l->line;
        write_number(w, 5, 1);
        write_unsigned(w, l->column);
        write_number(w, 1, 1);
    }
    write_number(w, 0, 1);
    write_unsigned(w, 9);
    write_number(w, 2, 1);
    write_number(w, u->address + u->code_size, 8);
    write_number(w, 0, 1);
    write_unsigned(w, 1);
    write_number(w, 1, 1);
    if (w->buffer->size - start - 4 > UINT32_MAX) {
        w->ok = 0;
    } else {
        patch_word(w, start, (uint32_t)(w->buffer->size - start - 4));
    }
}
static void type_reference(Writer* w, TypeReference* refs, size_t* count, uint32_t type) {
    refs[*count].offset = w->buffer->size;
    refs[*count].type = type;
    (*count)++;
    write_number(w, 0, 4);
}
static ArkLinkResult make_information(Writer* w, DebugUnit* u, size_t line_offset) {
    size_t reference_count = 0, reference_capacity = u->type_count + u->function_count;
    for (uint32_t i = 0; i < u->type_count; i++) {
        reference_capacity += u->types[i].field_count;
    }
    for (uint32_t i = 0; i < u->function_count; i++) {
        reference_capacity += u->functions[i].variable_count;
    }
    TypeReference* refs = calloc(reference_capacity ? reference_capacity : 1, sizeof(*refs));
    uint32_t* type_offsets = calloc((size_t)u->type_count + 1, sizeof(*type_offsets));
    if (!refs || !type_offsets) {
        free(refs);
        free(type_offsets);
        return ARK_LINK_ERR_MEMORY;
    }
    int format_error = 0;
    size_t start = w->buffer->size;
    write_number(w, 0, 4);
    write_number(w, 4, 2);
    write_number(w, 0, 4);
    write_number(w, 8, 1);
    write_unsigned(w, 1);
    write_string(w, "Kairote SelfHost native");
    write_number(w, 0x0002, 2);
    if (u->file_count) {
        write_text(w, u->files[0]);
    } else {
        write_string(w, "<source>");
    }
    write_number(w, line_offset, 4);
    write_number(w, u->address, 8);
    write_number(w, u->code_size, 8);
    for (uint32_t i = 0; i < u->type_count; i++) {
        Type* t = &u->types[i];
        type_offsets[t->id] = (uint32_t)(w->buffer->size - start);
        if (t->kind == 1) {
            write_unsigned(w, 2);
            write_text(w, t->name);
            write_number(w, t->size, 4);
            write_number(w, t->encoding, 1);
        } else if (t->kind == 2) {
            write_unsigned(w, t->element ? 3 : 9);
            write_number(w, 8, 1);
            if (t->element) {
                type_reference(w, refs, &reference_count, t->element);
            }
        } else if (t->kind == 3) {
            write_unsigned(w, 4);
            write_text(w, t->name);
            write_number(w, t->size, 4);
            for (uint32_t j = 0; j < t->field_count; j++) {
                Field* f = &t->fields[j];
                write_unsigned(w, 5);
                write_text(w, f->name);
                type_reference(w, refs, &reference_count, f->type);
                write_number(w, f->offset, 4);
            }
            write_unsigned(w, 0);
        } else {
            write_unsigned(w, 6);
            type_reference(w, refs, &reference_count, t->element);
            write_number(w, t->size, 4);
            write_unsigned(w, 7);
            write_number(w, t->count, 4);
            write_unsigned(w, 0);
        }
    }
    for (uint32_t i = 0; i < u->function_count; i++) {
        Function* f = &u->functions[i];
        write_unsigned(w, f->result ? 8 : 12);
        write_text(w, f->name);
        write_number(w, u->address + f->offset, 8);
        write_number(w, f->size, 8);
        write_unsigned(w, f->file + 1);
        write_unsigned(w, f->line);
        write_unsigned(w, f->column);
        if (f->result) {
            type_reference(w, refs, &reference_count, f->result);
        }
        write_unsigned(w, 1);
        write_number(w, 0x56, 1);
        write_number(w, 1, 1); /* frame_base = DW_OP_reg6 */
        for (uint32_t j = 0; j < f->variable_count; j++) {
            Variable* v = &f->variables[j];
            write_unsigned(w, v->parameter ? 10 : 11);
            write_text(w, v->name);
            type_reference(w, refs, &reference_count, v->type);
            Writer expression = {ark_buffer_create(16, 0), 1};
            if (!expression.buffer) {
                w->ok = 0;
                break;
            }
            write_number(&expression, 0x91, 1);
            write_signed(&expression, v->displacement);
            write_unsigned(w, expression.buffer->size);
            write_bytes(w, expression.buffer->data, expression.buffer->size);
            ark_buffer_destroy(expression.buffer);
        }
        write_unsigned(w, 0);
    }
    write_unsigned(w, 0);
    for (size_t i = 0; i < reference_count; i++) {
        if (!refs[i].type || refs[i].type > u->type_count) {
            format_error = 1;
            w->ok = 0;
            break;
        }
        patch_word(w, refs[i].offset, type_offsets[refs[i].type]);
    }
    if (w->buffer->size - start - 4 > UINT32_MAX) {
        format_error = 1;
        w->ok = 0;
    } else {
        patch_word(w, start, (uint32_t)(w->buffer->size - start - 4));
    }
    ArkLinkResult result = w->ok ? ARK_LINK_OK : (format_error ? ARK_LINK_ERR_FORMAT : ARK_LINK_ERR_MEMORY);
    free(type_offsets);
    free(refs);
    return result;
}

static ArkLinkResult append_sections(ArkBackendOutput* output, Writer* abbrev, Writer* info, Writer* lines) {
    if (output->size < sizeof(Elf64_Ehdr)) {
        return ARK_LINK_ERR_FORMAT;
    }
    Elf64_Ehdr header;
    memcpy(&header, output->data, sizeof(header));
    if (memcmp(header.e_ident, ELFMAG, SELFMAG) || header.e_ident[EI_CLASS] != ELFCLASS64 ||
        header.e_shentsize != sizeof(Elf64_Shdr) || header.e_shnum < 1 || header.e_shnum > UINT16_MAX - 3 ||
        header.e_shstrndx >= header.e_shnum ||
        !bounded(header.e_shoff, (size_t)header.e_shnum * sizeof(Elf64_Shdr), output->size)) {
        return ARK_LINK_ERR_FORMAT;
    }
    size_t count = (size_t)header.e_shnum + 3;
    Elf64_Shdr* sections = calloc(count, sizeof(*sections));
    if (!sections) {
        return ARK_LINK_ERR_MEMORY;
    }
    memcpy(sections, output->data + header.e_shoff, (size_t)header.e_shnum * sizeof(*sections));
    Elf64_Shdr* names = &sections[header.e_shstrndx];
    if (!bounded(names->sh_offset, names->sh_size, output->size) || names->sh_size > UINT32_MAX - 40) {
        free(sections);
        return ARK_LINK_ERR_FORMAT;
    }
    Writer merged = {ark_buffer_create(output->size, 0), 1};
    if (!merged.buffer) {
        free(sections);
        return ARK_LINK_ERR_MEMORY;
    }
    write_bytes(&merged, output->data, output->size);
    ArkBuffer* strings = ark_buffer_create((size_t)names->sh_size + 40, 0);
    if (!strings) {
        free(sections);
        ark_buffer_destroy(merged.buffer);
        return ARK_LINK_ERR_MEMORY;
    }
    ark_buffer_append(strings, output->data + names->sh_offset, names->sh_size);
    const char* titles[] = {".debug_abbrev", ".debug_info", ".debug_line"};
    Writer* payload[] = {abbrev, info, lines};
    for (size_t i = 0; i < 3; i++) {
        Elf64_Shdr* s = &sections[header.e_shnum + i];
        s->sh_name = ark_buffer_add_string(strings, titles[i]);
        s->sh_type = SHT_PROGBITS;
        s->sh_addralign = 1;
        s->sh_offset = merged.buffer->size;
        s->sh_size = payload[i]->buffer->size;
        write_bytes(&merged, payload[i]->buffer->data, payload[i]->buffer->size);
        if (s->sh_name == UINT32_MAX) {
            merged.ok = 0;
        }
    }
    names->sh_offset = merged.buffer->size;
    names->sh_size = strings->size;
    write_bytes(&merged, strings->data, strings->size);
    ark_buffer_destroy(strings);
    while (merged.buffer->size & 7 && merged.ok) {
        write_number(&merged, 0, 1);
    }
    header.e_shoff = merged.buffer->size;
    header.e_shnum = (uint16_t)count;
    write_bytes(&merged, sections, count * sizeof(*sections));
    free(sections);
    if (!merged.ok) {
        ark_buffer_destroy(merged.buffer);
        return ARK_LINK_ERR_MEMORY;
    }
    memcpy(merged.buffer->data, &header, sizeof(header));
    free(output->data);
    output->data = merged.buffer->data;
    output->size = merged.buffer->size;
    merged.buffer->data = NULL;
    ark_buffer_destroy(merged.buffer);
    return ARK_LINK_OK;
}

static uint16_t pe_half(const uint8_t* p) {
    return (uint16_t)p[0] | (uint16_t)p[1] << 8;
}
static uint32_t pe_word(const uint8_t* p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static void pe_put_half(uint8_t* p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
static void pe_put_word(uint8_t* p, uint32_t v) {
    for (unsigned i = 0; i < 4; i++) {
        p[i] = (uint8_t)(v >> (8 * i));
    }
}

static ArkLinkResult append_pe_sections(ArkBackendOutput* output, Writer* abbrev, Writer* info, Writer* lines) {
    if (output->size < 64 || memcmp(output->data, "MZ", 2)) {
        return ARK_LINK_ERR_FORMAT;
    }
    size_t signature = pe_word(output->data + 60);
    if (!bounded(signature, 24, output->size) || memcmp(output->data + signature, "PE\0\0", 4)) {
        return ARK_LINK_ERR_FORMAT;
    }
    const uint8_t* coff = output->data + signature + 4;
    uint16_t count = pe_half(coff + 2), optional_size = pe_half(coff + 16);
    size_t optional = signature + 24, table = optional + optional_size;
    if (count > UINT16_MAX - 3 || optional_size < 240 || !bounded(optional, optional_size, output->size) ||
        pe_half(output->data + optional) != 0x20b || !bounded(table, (size_t)count * 40, output->size) ||
        pe_word(coff + 8) || pe_word(coff + 12)) {
        return ARK_LINK_ERR_FORMAT;
    }
    uint32_t section_align = pe_word(output->data + optional + 32), file_align = pe_word(output->data + optional + 36);
    uint32_t old_headers = pe_word(output->data + optional + 60), old_image = pe_word(output->data + optional + 56);
    if (!section_align || (section_align & (section_align - 1)) || !file_align || (file_align & (file_align - 1)) ||
        old_headers > output->size || table + (size_t)count * 40 > old_headers) {
        return ARK_LINK_ERR_FORMAT;
    }
    size_t headers_end = table + ((size_t)count + 3) * 40;
    if (headers_end > UINT32_MAX - file_align) {
        return ARK_LINK_ERR_FORMAT;
    }
    size_t headers = (headers_end + file_align - 1) & ~(size_t)(file_align - 1);
    if (headers < old_headers) {
        headers = old_headers;
    }
    size_t extra = headers - old_headers;
    if (output->size > UINT32_MAX - extra) {
        return ARK_LINK_ERR_FORMAT;
    }
    Writer merged = {ark_buffer_create(output->size + extra, 0), 1};
    if (!merged.buffer) {
        return ARK_LINK_ERR_MEMORY;
    }
    write_bytes(&merged, output->data, old_headers);
    while (merged.buffer->size < headers && merged.ok) {
        write_number(&merged, 0, 1);
    }
    write_bytes(&merged, output->data + old_headers, output->size - old_headers);
    if (!merged.ok) {
        ark_buffer_destroy(merged.buffer);
        return ARK_LINK_ERR_MEMORY;
    }
    for (size_t i = 0; i < count; i++) {
        uint8_t* section = merged.buffer->data + table + i * 40;
        for (size_t field = 20; field <= 28; field += 4) {
            uint32_t offset = pe_word(section + field);
            if (offset) {
                if (offset > UINT32_MAX - extra) {
                    ark_buffer_destroy(merged.buffer);
                    return ARK_LINK_ERR_FORMAT;
                }
                pe_put_word(section + field, offset + (uint32_t)extra);
            }
        }
    }
    uint64_t virtual_end = old_image;
    const char* titles[] = {".debug_abbrev", ".debug_info", ".debug_line"};
    Writer* payload[] = {abbrev, info, lines};
    Writer names = {ark_buffer_create(64, 0), 1};
    if (!names.buffer) {
        ark_buffer_destroy(merged.buffer);
        return ARK_LINK_ERR_MEMORY;
    }
    write_number(&names, 0, 4);
    int format_error = 0;
    for (size_t i = 0; i < 3; i++) {
        while (merged.buffer->size & (file_align - 1) && merged.ok) {
            write_number(&merged, 0, 1);
        }
        if (!merged.ok) {
            break;
        }
        size_t raw = merged.buffer->size, size = payload[i]->buffer->size;
        uint64_t raw_size = ((uint64_t)size + file_align - 1) & ~(uint64_t)(file_align - 1);
        virtual_end = (virtual_end + section_align - 1) & ~(uint64_t)(section_align - 1);
        if (raw > UINT32_MAX || size > UINT32_MAX || raw_size > UINT32_MAX || virtual_end > UINT32_MAX ||
            virtual_end + size > UINT32_MAX) {
            merged.ok = 0;
            format_error = 1;
            break;
        }
        size_t name = names.buffer->size;
        write_string(&names, titles[i]);
        uint8_t section[40] = {0};
        char label[9];
        snprintf(label, sizeof(label), "/%zu", name);
        memcpy(section, label, strlen(label));
        pe_put_word(section + 8, (uint32_t)size);
        pe_put_word(section + 12, (uint32_t)virtual_end);
        pe_put_word(section + 16, (uint32_t)raw_size);
        pe_put_word(section + 20, (uint32_t)raw);
        pe_put_word(section + 36, 0x42000040); /* read, discardable, initialized data */
        memcpy(merged.buffer->data + table + ((size_t)count + i) * 40, section, 40);
        write_bytes(&merged, payload[i]->buffer->data, size);
        while (merged.buffer->size < raw + raw_size && merged.ok) {
            write_number(&merged, 0, 1);
        }
        if (!merged.ok) {
            break;
        }
        virtual_end += size;
    }
    virtual_end = (virtual_end + section_align - 1) & ~(uint64_t)(section_align - 1);
    size_t strings = merged.buffer->size;
    if (strings > UINT32_MAX || virtual_end > UINT32_MAX || names.buffer->size > UINT32_MAX) {
        merged.ok = 0;
        format_error = 1;
    }
    if (!names.ok) {
        ark_buffer_destroy(names.buffer);
        ark_buffer_destroy(merged.buffer);
        return ARK_LINK_ERR_MEMORY;
    }
    if (!merged.ok) {
        ark_buffer_destroy(names.buffer);
        ark_buffer_destroy(merged.buffer);
        return format_error ? ARK_LINK_ERR_FORMAT : ARK_LINK_ERR_MEMORY;
    }
    patch_word(&names, 0, (uint32_t)names.buffer->size);
    write_bytes(&merged, names.buffer->data, names.buffer->size);
    ark_buffer_destroy(names.buffer);
    if (!merged.ok) {
        ark_buffer_destroy(merged.buffer);
        return ARK_LINK_ERR_MEMORY;
    }
    uint8_t* new_coff = merged.buffer->data + signature + 4;
    pe_put_half(new_coff + 2, count + 3);
    pe_put_word(new_coff + 8, (uint32_t)strings);
    pe_put_half(new_coff + 18, pe_half(new_coff + 18) & ~(uint16_t)0x0200);
    pe_put_word(merged.buffer->data + optional + 56, (uint32_t)virtual_end);
    pe_put_word(merged.buffer->data + optional + 60, (uint32_t)headers);
    for (size_t i = 0; i < output->section_count; i++) {
        if (output->section_maps[i].file_offset > UINT32_MAX - extra) {
            ark_buffer_destroy(merged.buffer);
            return ARK_LINK_ERR_FORMAT;
        }
    }
    for (size_t i = 0; i < output->section_count; i++) {
        if (output->section_maps[i].file_offset) {
            output->section_maps[i].file_offset += (uint32_t)extra;
        }
    }
    free(output->data);
    output->data = merged.buffer->data;
    output->size = merged.buffer->size;
    merged.buffer->data = NULL;
    ark_buffer_destroy(merged.buffer);
    return ARK_LINK_OK;
}

static ArkLinkResult append_native_debug(ArkLinkUnit* const* units, size_t count, ArkBackendOutput* output, int pe) {
    Writer abbrev = {ark_buffer_create(512, 0), 1}, info = {ark_buffer_create(1024, 0), 1},
           lines = {ark_buffer_create(1024, 0), 1};
    ArkLinkResult status = ARK_LINK_OK;
    size_t section_base = 0;
    int found = 0;
    if (!abbrev.buffer || !info.buffer || !lines.buffer) {
        status = ARK_LINK_ERR_MEMORY;
        goto done;
    }
    make_abbreviations(&abbrev);
    for (size_t i = 0; i < count && status == ARK_LINK_OK; i++) {
        const ArkLinkUnit* unit = units[i];
        if (!unit) {
            continue;
        }
        const ArkSymbolDesc* marker = NULL;
        size_t code_section = SIZE_MAX;
        for (size_t j = 0; j < unit->symbol_count; j++) {
            if (unit->symbols[j].name && strcmp(unit->symbols[j].name, "_KRT_DEBUG3_MANIFEST") == 0) {
                if (marker) {
                    status = ARK_LINK_ERR_FORMAT;
                    break;
                }
                marker = &unit->symbols[j];
            }
        }
        if (marker && status == ARK_LINK_OK) {
            for (size_t j = 0; j < unit->section_count; j++) {
                if (unit->sections[j].kind == ARK_SECTION_CODE) {
                    if (code_section != SIZE_MAX) {
                        status = ARK_LINK_ERR_FORMAT;
                        break;
                    }
                    code_section = j;
                }
            }
            if (marker->binding != ARK_BIND_LOCAL || marker->type != ARK_SYM_OBJECT || !marker->section_index ||
                marker->section_index > unit->section_count || code_section == SIZE_MAX ||
                section_base + code_section >= output->section_count) {
                status = ARK_LINK_ERR_FORMAT;
                break;
            }
            const ArkLinkSection* section = &unit->sections[marker->section_index - 1];
            if (section->kind != ARK_SECTION_RODATA || !bounded(marker->value, marker->size, section->size)) {
                status = ARK_LINK_ERR_FORMAT;
                break;
            }
            DebugUnit debug = {0};
            int parsed =
                unit_read(&debug, section->data + marker->value, marker->size, unit->sections[code_section].size,
                          output->image_base + output->section_maps[section_base + code_section].rva);
            if (parsed <= 0) {
                unit_destroy(&debug);
                status = parsed < 0 ? ARK_LINK_ERR_MEMORY : ARK_LINK_ERR_FORMAT;
                break;
            }
            size_t line_offset = lines.buffer->size;
            make_lines(&lines, &debug);
            ArkLinkResult info_status = make_information(&info, &debug, line_offset);
            if (info_status != ARK_LINK_OK) {
                status = info_status;
            }
            unit_destroy(&debug);
            found = 1;
        }
        section_base += unit->section_count;
    }
    if (status == ARK_LINK_OK && found) {
        if (!abbrev.ok || !info.ok || !lines.ok) {
            status = ARK_LINK_ERR_MEMORY;
        } else {
            status = pe ? append_pe_sections(output, &abbrev, &info, &lines)
                        : append_sections(output, &abbrev, &info, &lines);
        }
    }
done:
    ark_buffer_destroy(abbrev.buffer);
    ark_buffer_destroy(info.buffer);
    ark_buffer_destroy(lines.buffer);
    return status;
}

ArkLinkResult ark_debug_append_elf(ArkLinkUnit* const* units, size_t count, ArkBackendOutput* output) {
    return append_native_debug(units, count, output, 0);
}
ArkLinkResult ark_debug_append_pe(ArkLinkUnit* const* units, size_t count, ArkBackendOutput* output) {
    return append_native_debug(units, count, output, 1);
}
