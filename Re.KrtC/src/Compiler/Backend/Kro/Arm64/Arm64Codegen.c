#include "Arm64Codegen.h"
#include "../../../Frontend/Lexer/Tokenizer.h"
#include <stdlib.h>
#include <string.h>

/*
 * AArch64 (little endian) native backend, stage 2.
 *
 * Values live in 8-byte stack slots addressed off x29 and are shuttled through
 * x0/x1, so no register allocator is needed yet.  Control flow is emitted with
 * a fixup list: block starts are recorded as they are laid out and jumps are
 * patched once every block has an offset.
 */

#define ARM64_MAX_LOCALS 1024
#define ARM64_MAX_BLOCKS 4096
#define ARM64_MAX_FIXUPS 8192
#define ARM64_MAX_FUNCS 4096
#define ARM64_SLOT_SIZE 8
#define ARM64_NUM_ARG_REGS 8
#define ARM64_NOP 0xD503201Fu

/* condition codes */
#define COND_EQ 0
#define COND_NE 1
#define COND_HS 2
#define COND_LO 3
#define COND_MI 4
#define COND_HI 8
#define COND_LS 9
#define COND_GE 10
#define COND_LT 11
#define COND_GT 12
#define COND_LE 13

typedef struct {
    char* name;
    int slot;
    bool wide;
} Arm64Local;

typedef struct {
    uint32_t code_offset;
    uint32_t kind; /* 0 b, 1 b.cond, 2 cbz, 3 cbnz, 4 bl */
    uint32_t cond;
    int block_id;
    const char* func_name;
} Arm64Fixup;

typedef struct {
    KROWriter* writer;
    bool failed;
    KrtIRModule* module;
    KrtIRFunction* current_function;
    int slot_count;
    int frame_slots;
    Arm64Local locals[ARM64_MAX_LOCALS];
    int local_count;
    int temp_slot_of[KRT_ARM64_MAX_TEMPS];
    bool temp_wide[KRT_ARM64_MAX_TEMPS];
    uint32_t block_offset[ARM64_MAX_BLOCKS];
    Arm64Fixup fixups[ARM64_MAX_FIXUPS];
    int fixup_count;
    struct {
        const char* name;
        uint32_t offset;
    } funcs[ARM64_MAX_FUNCS];
    int func_count;
    uint32_t entry_func_offset;
    bool has_entry_func;
    int32_t* string_const_sym_indices;
    int string_const_count;
    char sym_prefix[64];
} Arm64Context;

static void arm64_fail(Arm64Context* ctx, const char* message) {
    KrtError("ARM64 backend: %s", message);
    if (ctx) {
        ctx->failed = true;
    }
}

static void emit_word(Arm64Context* ctx, uint32_t word) {
    if (ctx && ctx->writer) {
        kro_write_code(ctx->writer, &word, 4);
    }
}

static uint32_t encode_movz(int rd, uint16_t imm, int shift, bool is_64) {
    uint32_t op = is_64 ? 0xD2800000u : 0x52800000u;
    return op | ((uint32_t)(shift & 0x3) << 21) | ((uint32_t)imm << 5) | (uint32_t)(rd & 0x1F);
}

static uint32_t encode_movk(int rd, uint16_t imm, int shift, bool is_64) {
    uint32_t op = is_64 ? 0xF2800000u : 0x72800000u;
    return op | ((uint32_t)(shift & 0x3) << 21) | ((uint32_t)imm << 5) | (uint32_t)(rd & 0x1F);
}

static void emit_load_imm(Arm64Context* ctx, int reg, uint64_t value, bool is_64) {
    int chunks = is_64 ? 4 : 2;
    uint64_t masked = is_64 ? value : (value & 0xFFFFFFFFu);
    bool emitted = false;
    for (int i = 0; i < chunks; i++) {
        uint16_t half = (uint16_t)((masked >> (i * 16)) & 0xFFFFu);
        if (!emitted || half != 0) {
            emit_word(ctx, emitted ? encode_movk(reg, half, i, is_64) : encode_movz(reg, half, i, is_64));
            emitted = true;
        }
    }
    if (!emitted) {
        emit_word(ctx, encode_movz(reg, 0, 0, is_64));
    }
}

/* Keep permanent slots relative to x29 even when stackalloc or a call moves sp. */
static void emit_stack_access(Arm64Context* ctx, int reg, int slot, bool load, uint32_t base) {
    if (slot < 4096) {
        uint32_t op = load ? 0xF9400000u : 0xF9000000u;
        emit_word(ctx, op | ((uint32_t)slot << 10) | (base << 5) | (uint32_t)reg);
    } else {
        emit_load_imm(ctx, 15, (uint64_t)slot * ARM64_SLOT_SIZE, true);
        uint32_t op = load ? 0xF86F6800u : 0xF82F6800u; /* ldr/str Xt, [Xn, x15] */
        emit_word(ctx, op | (base << 5) | (uint32_t)reg);
    }
}

static void emit_slot_access(Arm64Context* ctx, int reg, int slot, bool load) {
    emit_stack_access(ctx, reg, slot, load, 29);
}

static void emit_slot_address(Arm64Context* ctx, int slot) {
    uint32_t offset = (uint32_t)slot * ARM64_SLOT_SIZE;
    if (offset <= 4095) {
        emit_word(ctx, 0x910003A0u | (offset << 10)); /* add x0, x29, #offset */
    } else {
        emit_load_imm(ctx, 0, offset, true);
        emit_word(ctx, 0x8B0003A0u); /* add x0, x29, x0 */
    }
}

static void emit_binary_reg(Arm64Context* ctx, uint32_t base, int rd, int rn, int rm) {
    emit_word(ctx, base | ((uint32_t)(rm & 0x1F) << 16) | ((uint32_t)(rn & 0x1F) << 5) | (uint32_t)(rd & 0x1F));
}

static void emit_sp_adjust(Arm64Context* ctx, uint32_t delta, bool subtract) {
    while (delta > 0) {
        uint32_t step = delta > 4080 ? 4080u : delta;
        uint32_t base = subtract ? 0xD1000000u : 0x91000000u;
        emit_word(ctx, base | (step << 10) | (31u << 5) | 31u);
        delta -= step;
    }
}

static bool value_is_wide(const KrtIRValue* value) {
    return KrtTokenIntegerBits(value->value_type) > 64;
}

static bool is_float_type(KrtTokenType type) {
    return type == TOKEN_FLOAT32 || type == TOKEN_FLOAT64;
}

/* The most significant word also carries the sign extension of partial-width integers. */
static void emit_normalize(Arm64Context* ctx, KrtTokenType type, int reg) {
    int bits = KrtTokenIntegerBits(type);
    if (bits > 64) {
        bits -= 64;
        reg++;
    }
    if (bits > 0 && bits < 64) {
        uint32_t base = KrtTokenIsUnsigned(type) ? 0xD3400000u : 0x93400000u; /* ubfx / sbfx */
        emit_word(ctx, base | ((uint32_t)(bits - 1) << 10) | ((uint32_t)reg << 5) | (uint32_t)reg);
    }
}

/*
 * The language's runtime and the libraries embed Linux/x86-64 syscall numbers
 * (the frontend emits them straight into the IR).  AArch64 uses a different
 * numbering, so translate the ones whose signatures match.  Numbers without an
 * entry are passed through unchanged.
 */
static const uint32_t g_syscall_map[][2] = {
    {0, 63},    /* read */
    {1, 64},    /* write */
    {3, 57},    /* close */
    {5, 80},    /* fstat */
    {8, 62},    /* lseek */
    {9, 222},   /* mmap */
    {10, 226},  /* mprotect */
    {11, 215},  /* munmap */
    {12, 214},  /* brk */
    {16, 29},   /* ioctl */
    {60, 93},   /* exit */
    {97, 163},  /* getrlimit */
    {160, 164}, /* setrlimit */
    {231, 94},  /* exit_group */
};

#define SYSCALL_MAP_COUNT (sizeof(g_syscall_map) / sizeof(g_syscall_map[0]))

static uint32_t arm64_syscall_number(uint32_t x86_number) {
    for (size_t i = 0; i < SYSCALL_MAP_COUNT; i++) {
        if (g_syscall_map[i][0] == x86_number) {
            return g_syscall_map[i][1];
        }
    }
    return x86_number;
}

static void emit_branch_at(Arm64Context* ctx, uint32_t insn_offset, uint32_t insn, uint32_t target) {
    int64_t delta = (int64_t)target - (int64_t)insn_offset;
    uint32_t word = insn;
    if ((insn & 0xFC000000u) == 0x14000000u) { /* b */
        word = 0x14000000u | ((uint32_t)((delta >> 2) & 0x03FFFFFFu));
    } else if ((insn & 0x7E000000u) == 0x34000000u || (insn & 0xFF000000u) == 0x54000000u) {
        /* cbz, cbnz, b.cond: keep the register or condition field, replace imm19 */
        word = (insn & 0xFF00001Fu) | ((uint32_t)((delta >> 2) & 0x7FFFFu) << 5);
    } else if ((insn & 0x7E000000u) == 0x36000000u) {
        /* tbz, tbnz: keep the register and tested bit, replace imm14 */
        word = (insn & ~(0x3FFFu << 5)) | ((uint32_t)((delta >> 2) & 0x3FFFu) << 5);
    }
    KrtPatchCode(ctx->writer, insn_offset, &word, 4);
}

static void emit_load_indirect(Arm64Context* ctx, int address_reg, int size) {
    uint32_t base;
    switch (size) {
    case 1:
        base = 0x39400000u; /* ldrb wt, [xn] */
        break;
    case 2:
        base = 0x79400000u; /* ldrh wt, [xn] */
        break;
    case 4:
        base = 0xB9400000u; /* ldr wt, [xn] */
        break;
    default:
        base = 0xF9400000u; /* ldr xt, [xn] */
        break;
    }
    emit_word(ctx, base | ((uint32_t)(address_reg & 0x1F) << 5));
}

static void emit_store_indirect(Arm64Context* ctx, int address_reg, int value_reg, int size) {
    uint32_t base;
    switch (size) {
    case 1:
        base = 0x39000000u; /* strb wt, [xn] */
        break;
    case 2:
        base = 0x79000000u; /* strh wt, [xn] */
        break;
    case 4:
        base = 0xB9000000u; /* str wt, [xn] */
        break;
    default:
        base = 0xF9000000u; /* str xt, [xn] */
        break;
    }
    emit_word(ctx, base | ((uint32_t)(address_reg & 0x1F) << 5) | (uint32_t)(value_reg & 0x1F));
}

static int instruction_value_size(KrtIRInst* inst, int operand_index, int default_size) {
    if (!inst || operand_index < 0 || operand_index >= inst->operand_count) {
        return default_size;
    }
    KrtIRValue* size = &inst->operands[operand_index];
    if (size->type != KRT_IR_VALUE_IMM) {
        return default_size;
    }
    int value = (int)size->data.imm;
    return value == 1 || value == 2 || value == 4 || value == 8 || value == 16 ? value : default_size;
}

static bool value_is_const_int(KrtIRValue* value) {
    return value && (value->type == KRT_IR_VALUE_IMM || value->type == KRT_IR_VALUE_INTEGER);
}

static uint64_t value_const_int(KrtIRValue* value) {
    if (!value) {
        return 0;
    }
    return value->type == KRT_IR_VALUE_INTEGER ? (uint64_t)value->data.integer : (uint64_t)(int64_t)value->data.imm;
}

static bool resolve_const_count(KrtIRFunction* func, KrtIRValue* value, uint64_t* out) {
    if (!value) {
        return false;
    }
    if (value_is_const_int(value)) {
        *out = value_const_int(value);
        return true;
    }
    if (value->type != KRT_IR_VALUE_TEMP) {
        return false;
    }
    int index = value->data.index;
    for (KrtIRBasicBlock* block = func->entry_block; block; block = block->next) {
        for (KrtIRInst* inst = block->first_inst; inst; inst = inst->next) {
            if (inst->result.type != KRT_IR_VALUE_TEMP || inst->result.data.index != index) {
                continue;
            }
            if ((inst->opcode == KRT_IR_CAST || inst->opcode == KRT_IR_IMM || inst->opcode == KRT_IR_COPY) &&
                inst->operand_count >= 1 && value_is_const_int(&inst->operands[0])) {
                *out = value_const_int(&inst->operands[0]);
                return true;
            }
            return false;
        }
    }
    return false;
}

typedef struct {
    int gp;
    int fp;
    int stack;
} Arm64Arguments;

/* Both sides of a call must agree on register pairs and the aligned overflow area. */
static int next_argument(Arm64Arguments* args, KrtTokenType type, int* stack) {
    bool wide = KrtTokenIntegerBits(type) > 64;
    int* next = is_float_type(type) ? &args->fp : &args->gp;
    if (wide) {
        *next = (*next + 1) & ~1;
    }
    if (*next < ARM64_NUM_ARG_REGS) {
        int reg = *next;
        *next += wide ? 2 : 1;
        return reg;
    }
    if (wide) {
        args->stack = (args->stack + 1) & ~1;
    }
    *stack = args->stack;
    args->stack += wide ? 2 : 1;
    return -1;
}

static int argument_slot(Arm64Context* ctx, int index) {
    if (!ctx || !ctx->current_function || index < 0 || index > ctx->current_function->param_count ||
        (index > 0 && !ctx->current_function->params)) {
        KrtError("ARM64 backend: argument index %d is out of range", index);
        if (ctx) {
            ctx->failed = true;
        }
        return -1;
    }
    int slot = 2; /* x29 and x30 */
    for (int i = 0; i < index; i++) {
        KrtIRParam* param = &ctx->current_function->params[i];
        slot += !param->is_array && KrtTokenIntegerBits(param->type) > 64 ? 2 : 1;
    }
    return slot;
}

static int alloc_slot_for_bytes(Arm64Context* ctx, uint32_t bytes) {
    int base = ctx->slot_count;
    ctx->slot_count += (bytes + ARM64_SLOT_SIZE - 1) / ARM64_SLOT_SIZE;
    return base;
}

static int local_slot(Arm64Context* ctx, const char* name, bool wide) {
    if (!name) {
        return -1;
    }
    if (KrtIrModuleFindGlobal(ctx->module, name)) {
        return -1;
    }
    for (int i = 0; i < ctx->local_count; i++) {
        if (ctx->locals[i].name && strcmp(ctx->locals[i].name, name) == 0) {
            Arm64Local* local = &ctx->locals[i];
            if (local->slot < 0) {
                local->slot = alloc_slot_for_bytes(ctx, (local->wide || wide) ? 16 : 8);
            }
            return local->slot;
        }
    }
    if (ctx->local_count >= ARM64_MAX_LOCALS) {
        arm64_fail(ctx, "local variable storage limit exceeded");
        return -1;
    }
    Arm64Local* local = &ctx->locals[ctx->local_count++];
    local->name = (char*)name;
    local->wide = wide;
    local->slot = alloc_slot_for_bytes(ctx, wide ? 16 : 8);
    return local->slot;
}

static int temp_slot(Arm64Context* ctx, int index, bool wide) {
    if (index < 0 || index >= KRT_ARM64_MAX_TEMPS) {
        KrtError("ARM64 backend: temporary index %d exceeds storage limit", index);
        ctx->failed = true;
        return -1;
    }
    if (ctx->temp_slot_of[index] < 0) {
        bool wide_slot = wide || ctx->temp_wide[index];
        ctx->temp_slot_of[index] = alloc_slot_for_bytes(ctx, wide_slot ? 16 : 8);
    }
    return ctx->temp_slot_of[index];
}

static int value_slot(Arm64Context* ctx, KrtIRValue* value) {
    if (!value) {
        return -1;
    }
    switch (value->type) {
    case KRT_IR_VALUE_VAR:
        return local_slot(ctx, value->data.name, value_is_wide(value));
    case KRT_IR_VALUE_TEMP:
        return temp_slot(ctx, value->data.index, value_is_wide(value));
    case KRT_IR_VALUE_ARG:
        return argument_slot(ctx, value->data.index);
    default:
        return -1;
    }
}

static void note_local_width(Arm64Context* ctx, const char* name, bool wide) {
    if (!name || KrtIrModuleFindGlobal(ctx->module, name)) {
        return;
    }
    for (int i = 0; i < ctx->local_count; i++) {
        if (ctx->locals[i].name && strcmp(ctx->locals[i].name, name) == 0) {
            ctx->locals[i].wide = ctx->locals[i].wide || wide;
            return;
        }
    }
    if (ctx->local_count >= ARM64_MAX_LOCALS) {
        arm64_fail(ctx, "local variable storage limit exceeded");
        return;
    }
    Arm64Local* local = &ctx->locals[ctx->local_count++];
    local->name = (char*)name;
    local->slot = -1;
    local->wide = wide;
}

static void note_value_width(Arm64Context* ctx, KrtIRValue* value, bool force_wide) {
    if (!value) {
        return;
    }
    bool wide = force_wide || value_is_wide(value);
    if (value->type == KRT_IR_VALUE_TEMP) {
        if (value->data.index >= 0 && value->data.index < KRT_ARM64_MAX_TEMPS && wide) {
            ctx->temp_wide[value->data.index] = true;
        }
    } else if (value->type == KRT_IR_VALUE_VAR) {
        note_local_width(ctx, value->data.name, wide);
    }
}

static void plan_frame(Arm64Context* ctx, KrtIRFunction* func) {
    ctx->slot_count = 0;
    ctx->local_count = 0;
    for (int i = 0; i < KRT_ARM64_MAX_TEMPS; i++) {
        ctx->temp_slot_of[i] = -1;
        ctx->temp_wide[i] = false;
    }
    /* Collect the widest access per temp index and local name before assigning slots. */
    for (KrtIRBasicBlock* block = func->entry_block; block; block = block->next) {
        for (KrtIRInst* inst = block->first_inst; inst; inst = inst->next) {
            for (int i = 0; i < inst->operand_count; i++) {
                bool wide_operand = (inst->opcode == KRT_IR_STOREPTR || inst->opcode == KRT_IR_ARRAY_STORE) && i == 2 &&
                                    instruction_value_size(inst, 3, 8) == 16;
                note_value_width(ctx, &inst->operands[i], wide_operand);
            }
            bool wide_result = inst->opcode == KRT_IR_LOADPTR && instruction_value_size(inst, 2, 8) == 16;
            note_value_width(ctx, &inst->result, wide_result);
        }
    }
    int argument_base = argument_slot(ctx, func->param_count);
    ctx->slot_count = argument_base >= 0 ? argument_base : 2;
    if (ctx->failed) {
        ctx->frame_slots = ctx->slot_count;
        return;
    }
    for (KrtIRBasicBlock* block = func->entry_block; block; block = block->next) {
        for (KrtIRInst* inst = block->first_inst; inst; inst = inst->next) {
            for (int i = 0; i < inst->operand_count; i++) {
                value_slot(ctx, &inst->operands[i]);
            }
            value_slot(ctx, &inst->result);
        }
    }
    ctx->frame_slots = ctx->slot_count;
}

static int frame_size(Arm64Context* ctx) {
    int bytes = ctx->frame_slots * ARM64_SLOT_SIZE;
    return (bytes + 15) & ~15;
}

static void record_block_start(Arm64Context* ctx, KrtIRBasicBlock* block) {
    if (!block || block->id < 0 || block->id >= ARM64_MAX_BLOCKS) {
        KrtError("ARM64 backend: block index exceeds storage limit");
        ctx->failed = true;
        return;
    }
    ctx->block_offset[block->id] = kro_get_code_offset(ctx->writer);
}

static void add_fixup(Arm64Context* ctx, uint32_t kind, uint32_t cond, int block_id, const char* func_name) {
    if (ctx->fixup_count >= ARM64_MAX_FIXUPS) {
        KrtError("ARM64 backend: branch fixup storage limit exceeded");
        ctx->failed = true;
        return;
    }
    Arm64Fixup* fix = &ctx->fixups[ctx->fixup_count++];
    fix->code_offset = kro_get_code_offset(ctx->writer);
    fix->kind = kind;
    fix->cond = cond;
    fix->block_id = block_id;
    fix->func_name = func_name;
}

static uint32_t find_func_offset(Arm64Context* ctx, const char* name) {
    for (int i = 0; i < ctx->func_count; i++) {
        if (ctx->funcs[i].name && strcmp(ctx->funcs[i].name, name) == 0) {
            return ctx->funcs[i].offset;
        }
    }
    return 0xFFFFFFFFu;
}

static void patch_fixups(Arm64Context* ctx) {
    for (int i = 0; i < ctx->fixup_count; i++) {
        Arm64Fixup* fix = &ctx->fixups[i];
        uint32_t target;
        if (fix->func_name) {
            target = find_func_offset(ctx, fix->func_name);
        } else if (fix->block_id >= 0 && fix->block_id < ARM64_MAX_BLOCKS) {
            target = ctx->block_offset[fix->block_id];
        } else {
            continue;
        }
        int64_t distance = (int64_t)target - (int64_t)fix->code_offset;
        uint32_t word;
        switch (fix->kind) {
        case 0: /* b */
            word = 0x14000000u | ((uint32_t)((distance >> 2) & 0x03FFFFFF));
            break;
        case 1: /* b.cond */
            word = 0x54000000u | ((uint32_t)((distance >> 2) & 0x7FFFF) << 5) | (fix->cond & 0xF);
            break;
        case 2: /* cbz */
            word = 0xB4000000u | ((uint32_t)((distance >> 2) & 0x7FFFF) << 5);
            break;
        case 3: /* cbnz */
            word = 0xB5000000u | ((uint32_t)((distance >> 2) & 0x7FFFF) << 5);
            break;
        default: /* bl */
            word = 0x94000000u | ((uint32_t)((distance >> 2) & 0x03FFFFFF));
            break;
        }
        KrtPatchCode(ctx->writer, fix->code_offset, &word, 4);
    }
}

static bool value_is_64(KrtIRValue* value) {
    if (!value) {
        return true;
    }
    if (value->value_type == TOKEN_FLOAT32) {
        return false;
    }
    if (value->value_type == TOKEN_FLOAT64) {
        return true;
    }
    int bits = KrtTokenIntegerBits(value->value_type);
    return bits == 0 || bits > 32;
}

static void emit_load_value(Arm64Context* ctx, KrtIRValue* value, int reg);
static void emit_store_result(Arm64Context* ctx, KrtIRInst* inst, int reg);

static void string_const_symbol_name(Arm64Context* ctx, int id, char* buffer, size_t size) {
    snprintf(buffer, size, "%sstr_const_%d", ctx->sym_prefix, id);
}

static bool value_is_float64(KrtIRValue* value) {
    return value && value->value_type == TOKEN_FLOAT64;
}

static void emit_gp_to_fp(Arm64Context* ctx, int gp, int fp, bool is64) {
    emit_word(ctx, (is64 ? 0x9E670000u : 0x1E270000u) | ((uint32_t)(gp & 0x1F) << 5) | (uint32_t)(fp & 0x1F));
}

static void emit_fp_to_gp(Arm64Context* ctx, int fp, int gp, bool is64) {
    emit_word(ctx, (is64 ? 0x9E660000u : 0x1E260000u) | ((uint32_t)(fp & 0x1F) << 5) | (uint32_t)(gp & 0x1F));
}

static void emit_load_float(Arm64Context* ctx, KrtIRValue* value, int fp_reg) {
    emit_load_value(ctx, value, 9);
    emit_gp_to_fp(ctx, 9, fp_reg, value_is_float64(value));
}

static void emit_store_float_result(Arm64Context* ctx, KrtIRInst* inst, int fp_reg) {
    emit_fp_to_gp(ctx, fp_reg, 9, value_is_float64(&inst->result));
    emit_store_result(ctx, inst, 9);
}

static void emit_symbol_address(Arm64Context* ctx, const char* name, int reg);

static void emit_load_value(Arm64Context* ctx, KrtIRValue* value, int reg) {
    if (!value) {
        arm64_fail(ctx, "cannot load a null value");
        return;
    }
    bool is_64 = value_is_64(value);
    switch (value->type) {
    case KRT_IR_VALUE_VOID:
        emit_load_imm(ctx, reg, 0, is_64);
        break;
    case KRT_IR_VALUE_INTEGER:
        emit_load_imm(ctx, reg, (uint64_t)value->data.integer, is_64);
        break;
    case KRT_IR_VALUE_IMM:
        emit_load_imm(ctx, reg, (uint64_t)(int64_t)value->data.imm, is_64);
        break;
    case KRT_IR_VALUE_IMM_F: {
        uint64_t bits = 0;
        if (is_64) {
            memcpy(&bits, &value->data.imm, sizeof(bits));
        } else {
            float narrowed = (float)value->data.imm;
            memcpy(&bits, &narrowed, sizeof(narrowed));
        }
        emit_load_imm(ctx, reg, bits, is_64);
        break;
    }
    case KRT_IR_VALUE_FUNCTION:
        emit_symbol_address(ctx, value->data.function_name, reg);
        break;
    case KRT_IR_VALUE_VAR:
    case KRT_IR_VALUE_TEMP:
    case KRT_IR_VALUE_ARG: {
        int slot = value_slot(ctx, value);
        if (slot >= 0) {
            emit_slot_access(ctx, reg, slot, true);
        } else if (value->type == KRT_IR_VALUE_VAR && value->data.name &&
                   KrtIrModuleFindGlobal(ctx->module, value->data.name)) {
            emit_symbol_address(ctx, value->data.name, reg);
            emit_word(ctx, 0xF9400000u | ((uint32_t)reg << 5) | (uint32_t)reg); /* ldr Xt, [Xt] */
        } else {
            arm64_fail(ctx, "value has no storage slot");
            return;
        }
        break;
    }
    case KRT_IR_VALUE_STRING_CONST: {
        int id = value->data.string_const_id;
        if (id >= 0 && id < ctx->string_const_count && ctx->string_const_sym_indices &&
            ctx->string_const_sym_indices[id] >= 0) {
            char name[96];
            string_const_symbol_name(ctx, id, name, sizeof(name));
            emit_symbol_address(ctx, name, reg);
        } else {
            KrtError("ARM64 backend: string constant index %d is invalid", id);
            ctx->failed = true;
            return;
        }
        break;
    }
    default:
        KrtError("ARM64 backend: unsupported value type %d", (int)value->type);
        ctx->failed = true;
        return;
    }
    if (!value_is_wide(value)) {
        emit_normalize(ctx, value->value_type, reg);
    }
}

static void emit_load_pair(Arm64Context* ctx, KrtIRValue* value, int reg) {
    emit_load_value(ctx, value, reg);
    if (ctx->failed) {
        return;
    }
    if (!value_is_wide(value)) {
        if (KrtTokenIsUnsigned(value->value_type)) {
            emit_load_imm(ctx, reg + 1, 0, true);
        } else {
            emit_word(ctx, 0x937FFC00u | ((uint32_t)reg << 5) | (uint32_t)(reg + 1)); /* asr #63 */
        }
        return;
    }

    int slot = value_slot(ctx, value);
    if (slot >= 0) {
        emit_slot_access(ctx, reg + 1, slot + 1, true);
    } else if (value->type == KRT_IR_VALUE_INTEGER) {
        emit_load_imm(ctx, reg + 1, (uint64_t)(value->data.integer >> 64), true);
    } else if (value->type == KRT_IR_VALUE_VAR && value->data.name &&
               KrtIrModuleFindGlobal(ctx->module, value->data.name)) {
        emit_symbol_address(ctx, value->data.name, 12);
        emit_word(ctx, 0xF9400580u | (uint32_t)(reg + 1)); /* ldr Xt, [x12, #8] */
    } else {
        arm64_fail(ctx, "wide value has no storage slot");
        return;
    }
    emit_normalize(ctx, value->value_type, reg);
}

static void emit_load_as(Arm64Context* ctx, KrtIRValue* value, int reg, KrtTokenType type) {
    if (KrtTokenIntegerBits(type) > 64) {
        emit_load_pair(ctx, value, reg);
    } else {
        emit_load_value(ctx, value, reg);
    }
    if (type != value->value_type) {
        emit_normalize(ctx, type, reg);
    }
}

static void emit_store_result(Arm64Context* ctx, KrtIRInst* inst, int reg) {
    bool wide =
        value_is_wide(&inst->result) || (inst->opcode == KRT_IR_LOADPTR && instruction_value_size(inst, 2, 8) == 16);
    int slot = value_slot(ctx, &inst->result);
    if (slot >= 0) {
        emit_slot_access(ctx, reg, slot, false);
        if (wide) {
            emit_slot_access(ctx, reg + 1, slot + 1, false);
        }
    } else if (inst->result.type == KRT_IR_VALUE_VAR && inst->result.data.name &&
               KrtIrModuleFindGlobal(ctx->module, inst->result.data.name)) {
        emit_symbol_address(ctx, inst->result.data.name, 12);
        emit_word(ctx, 0xF9000180u | (uint32_t)reg); /* str Xt, [x12] */
        if (wide) {
            emit_word(ctx, 0xF9000580u | (uint32_t)(reg + 1)); /* str Xt, [x12, #8] */
        }
    } else {
        arm64_fail(ctx, "result has no storage slot");
    }
}

static void emit_symbol_address(Arm64Context* ctx, const char* name, int reg) {
    int sym = name ? kro_find_symbol(ctx->writer, name) : -1;
    if (sym < 0 && name) {
        sym = kro_add_undefined_symbol(ctx->writer, name);
    }
    if (sym < 0) {
        KrtError("ARM64 backend: cannot reference symbol %s", name ? name : "?");
        ctx->failed = true;
        return;
    }
    uint32_t adrp_offset = kro_get_code_offset(ctx->writer);
    emit_word(ctx, 0x90000000u | (uint32_t)(reg & 0x1F));
    kro_add_reloc(ctx->writer, KRO_SEC_TEXT, adrp_offset, sym, KRT_KRO_RELOC_AARCH64_ADR_PREL_PG_HI21, 0);
    uint32_t add_offset = kro_get_code_offset(ctx->writer);
    emit_word(ctx, 0x91000000u | ((uint32_t)(reg & 0x1F) << 5) | (uint32_t)(reg & 0x1F));
    kro_add_reloc(ctx->writer, KRO_SEC_TEXT, add_offset, sym, KRT_KRO_RELOC_AARCH64_ADD_ABS_LO12_NC, 0);
}

static void emit_return_sequence(Arm64Context* ctx) {
    emit_word(ctx, 0x910003BFu); /* mov sp, x29 */
    emit_word(ctx, 0xA8C17BFDu); /* ldp x29, x30, [sp], #16 */
    emit_sp_adjust(ctx, (uint32_t)frame_size(ctx) - 16, false);
    emit_word(ctx, 0xD65F03C0u); /* ret */
}

static uint32_t comparison_condition(KrtIROpcode opcode, bool is_unsigned) {
    switch (opcode) {
    case KRT_IR_EQ:
        return COND_EQ;
    case KRT_IR_NE:
        return COND_NE;
    case KRT_IR_LT:
        return is_unsigned ? COND_LO : COND_LT;
    case KRT_IR_GT:
        return is_unsigned ? COND_HI : COND_GT;
    case KRT_IR_LE:
        return is_unsigned ? COND_LS : COND_LE;
    case KRT_IR_GE:
        return is_unsigned ? COND_HS : COND_GE;
    default:
        return COND_EQ;
    }
}

static void emit_comparison(Arm64Context* ctx, KrtIRInst* inst) {
    if (inst->operand_count < 2) {
        arm64_fail(ctx, "comparison requires two operands");
        return;
    }
    KrtIRValue* left = &inst->operands[0];
    KrtIRValue* right = &inst->operands[1];
    KrtTokenType type = KrtTokenIntegerCommon(left->value_type, right->value_type);
    bool is_unsigned = KrtTokenIsUnsigned(type);
    uint32_t cond = comparison_condition(inst->opcode, is_unsigned);
    emit_load_as(ctx, left, 0, type);
    emit_load_as(ctx, right, 2, type);
    if (KrtTokenIntegerBits(type) <= 64) {
        emit_word(ctx, 0xEB02001Fu); /* cmp x0, x2 */
    } else if (inst->opcode == KRT_IR_EQ || inst->opcode == KRT_IR_NE) {
        emit_word(ctx, 0xEB03003Fu); /* cmp x1, x3 */
        emit_word(ctx, 0xFA420000u); /* ccmp x0, x2, #0, eq */
    } else if (inst->opcode == KRT_IR_GT || inst->opcode == KRT_IR_LE) {
        /* Reverse the subtraction so only the final carry or sign/overflow flags matter. */
        emit_word(ctx, 0xEB00005Fu); /* cmp x2, x0 */
        emit_word(ctx, 0xFA01007Fu); /* sbcs xzr, x3, x1 */
        cond = comparison_condition(inst->opcode == KRT_IR_GT ? KRT_IR_LT : KRT_IR_GE, is_unsigned);
    } else {
        emit_word(ctx, 0xEB02001Fu); /* cmp x0, x2 */
        emit_word(ctx, 0xFA03003Fu); /* sbcs xzr, x1, x3 */
    }
    emit_word(ctx, 0x9A9F07E0u | ((cond ^ 1) << 12)); /* cset x0, cond */
    emit_store_result(ctx, inst, 0);
}

static uint32_t emit_arguments(Arm64Context* ctx, KrtIRInst* inst) {
    Arm64Arguments layout = {0};
    for (int i = 1; i < inst->operand_count; i++) {
        int stack;
        next_argument(&layout, inst->operands[i].value_type, &stack);
    }
    uint32_t bytes = ((uint32_t)layout.stack * ARM64_SLOT_SIZE + 15u) & ~15u;
    emit_sp_adjust(ctx, bytes, true);
    Arm64Arguments args = {0};
    for (int i = 1; i < inst->operand_count; i++) {
        KrtIRValue* arg = &inst->operands[i];
        int stack = 0;
        int reg = next_argument(&args, arg->value_type, &stack);
        if (reg >= 0 && is_float_type(arg->value_type)) {
            emit_load_float(ctx, arg, reg);
        } else {
            emit_load_as(ctx, arg, reg < 0 ? 10 : reg, arg->value_type);
            if (reg < 0) {
                emit_stack_access(ctx, 10, stack, false, 31);
                if (value_is_wide(arg)) {
                    emit_stack_access(ctx, 11, stack + 1, false, 31);
                }
            }
        }
    }
    return bytes;
}

static void emit_parameters(Arm64Context* ctx, KrtIRFunction* func) {
    if (func->param_count > 0 && !func->params) {
        KrtError("ARM64 backend: function %s declares %d parameters but has no parameter table",
                 func->name ? func->name : "?", func->param_count);
        ctx->failed = true;
        return;
    }
    Arm64Arguments args = {0};
    int incoming = frame_size(ctx) / ARM64_SLOT_SIZE;
    for (int i = 0; i < func->param_count; i++) {
        KrtTokenType type = func->params[i].is_array ? TOKEN_EOF : func->params[i].type;
        int slot = argument_slot(ctx, i);
        if (slot < 0) {
            return;
        }
        int stack = 0;
        int reg = next_argument(&args, type, &stack);
        if (reg >= 0 && is_float_type(type)) {
            emit_fp_to_gp(ctx, reg, 9, type == TOKEN_FLOAT64);
            emit_slot_access(ctx, 9, slot, false);
        } else {
            int words = KrtTokenIntegerBits(type) > 64 ? 2 : 1;
            for (int word = 0; word < words; word++) {
                if (reg < 0) {
                    emit_slot_access(ctx, 10, incoming + stack + word, true);
                }
                emit_slot_access(ctx, reg < 0 ? 10 : reg + word, slot + word, false);
            }
        }
    }
}

static void emit_call(Arm64Context* ctx, KrtIRInst* inst) {
    if (inst->operand_count < 1) {
        arm64_fail(ctx, "CALL requires a callee operand");
        return;
    }
    const char* name = inst->operands[0].type == KRT_IR_VALUE_FUNCTION ? inst->operands[0].data.function_name : NULL;
    if (inst->opcode != KRT_IR_CALL_INDIRECT && !name) {
        arm64_fail(ctx, "CALL requires a function name");
        return;
    }
    uint32_t stack_bytes = emit_arguments(ctx, inst);
    if (inst->opcode == KRT_IR_CALL_INDIRECT) {
        emit_load_value(ctx, &inst->operands[0], 16);
        emit_word(ctx, 0xD63F0200u); /* blr x16 */
    } else if (find_func_offset(ctx, name) != 0xFFFFFFFFu) {
        add_fixup(ctx, 4, 0, -1, name);
        emit_word(ctx, 0x94000000u); /* bl (patched) */
    } else {
        /* Defined in another object: leave a CALL26 relocation for the linker. */
        int sym = kro_find_symbol(ctx->writer, name);
        if (sym < 0) {
            sym = kro_add_undefined_symbol(ctx->writer, name);
        }
        if (sym < 0) {
            KrtError("ARM64 backend: cannot reference symbol %s", name);
            ctx->failed = true;
            return;
        }
        uint32_t reloc_offset = kro_get_code_offset(ctx->writer);
        emit_word(ctx, 0x94000000u);
        kro_add_reloc(ctx->writer, KRO_SEC_TEXT, reloc_offset, sym, KRT_KRO_RELOC_AARCH64_CALL26, 0);
    }
    emit_sp_adjust(ctx, stack_bytes, false);
    if (is_float_type(inst->result.value_type)) {
        emit_store_float_result(ctx, inst, 0);
    } else {
        emit_store_result(ctx, inst, 0);
    }
}

static bool emit_runtime_call(Arm64Context* ctx, const char* name) {
    int sym = name ? kro_find_symbol(ctx->writer, name) : -1;
    if (sym < 0 && name) {
        sym = kro_add_undefined_symbol(ctx->writer, name);
    }
    if (sym < 0) {
        KrtError("ARM64 backend: cannot reference runtime symbol %s", name ? name : "?");
        ctx->failed = true;
        return false;
    }
    uint32_t reloc_offset = kro_get_code_offset(ctx->writer);
    emit_word(ctx, 0x94000000u); /* bl runtime */
    kro_add_reloc(ctx->writer, KRO_SEC_TEXT, reloc_offset, sym, KRT_KRO_RELOC_AARCH64_CALL26, 0);
    return true;
}

static void emit_truth_value(Arm64Context* ctx, KrtIRValue* value) {
    if (value_is_wide(value)) {
        emit_load_pair(ctx, value, 0);
        emit_word(ctx, 0xAA010000u); /* orr x0, x0, x1 */
    } else {
        emit_load_value(ctx, value, 0);
        if (is_float_type(value->value_type)) {
            /* Discard only the sign bit. Both signed zeros are false. */
            emit_word(ctx, value_is_float64(value) ? 0xD37FF800u : 0x531F7800u); /* lsl x0/w0, x0/w0, #1 */
        }
    }
}

/* Conditionally negate a pair using a mask of zero or minus one. */
static void emit_apply_sign(Arm64Context* ctx, int reg, int mask) {
    emit_binary_reg(ctx, 0xCA000000u, reg, reg, mask);         /* eor */
    emit_binary_reg(ctx, 0xCA000000u, reg + 1, reg + 1, mask); /* eor */
    emit_binary_reg(ctx, 0xEB000000u, reg, reg, mask);         /* subs */
    emit_binary_reg(ctx, 0xDA000000u, reg + 1, reg + 1, mask); /* sbc */
}

static void emit_wide_to_float(Arm64Context* ctx, KrtIRValue* src, bool is64) {
    emit_load_pair(ctx, src, 0);
    bool signed_value = !KrtTokenIsUnsigned(src->value_type);
    if (signed_value) {
        emit_word(ctx, 0x937FFC29u); /* asr x9, x1, #63 */
        emit_apply_sign(ctx, 0, 9);
    }

    /* Shift the magnitude right by the bit length of its high word. Keep a
     * sticky bit for discarded digits so UCVTF rounds to nearest/even once.
     * Variable shifts mask the count, so 0 and 64 need separate handling. */
    emit_word(ctx, 0xDAC01022u); /* clz x2, x1 */
    emit_load_imm(ctx, 3, 64, true);
    emit_word(ctx, 0xCB020063u);                      /* sub x3, x3, x2 */
    emit_word(ctx, 0x9AC22004u);                      /* lsl x4, x0, x2 */
    emit_word(ctx, 0xF100007Fu);                      /* cmp x3, #0 */
    emit_word(ctx, 0xFA401884u);                      /* ccmp x4, #0, #4, ne */
    emit_word(ctx, 0x9A9F07E4u);                      /* cset x4, ne */
    emit_word(ctx, 0x9AC32400u);                      /* lsr x0, x0, x3 */
    emit_word(ctx, 0xF100005Fu);                      /* cmp x2, #0 */
    emit_word(ctx, 0x9A8003E0u);                      /* csel x0, xzr, x0, eq */
    emit_word(ctx, 0x9AC22021u);                      /* lsl x1, x1, x2 */
    emit_word(ctx, 0xAA010000u);                      /* orr x0, x0, x1 */
    emit_word(ctx, 0xAA040000u);                      /* orr x0, x0, x4 */
    emit_word(ctx, is64 ? 0x9E630000u : 0x9E230000u); /* ucvtf d0/s0, x0 */
    emit_fp_to_gp(ctx, 0, 0, is64);
    /* The conversion has already rounded. Restore the exponent and sign. */
    emit_word(ctx, is64 ? 0x8B03D000u : 0x0B035C00u); /* add x0, x0, x3, lsl #52 (s: #23) */
    if (signed_value) {
        emit_word(ctx, is64 ? 0xAA09FC00u : 0x2A097C00u); /* orr x0, x0, x9, lsl #63 (s: #31) */
    }
}

static void emit_double_value(Arm64Context* ctx, KrtIRValue* value) {
    if (is_float_type(value->value_type)) {
        emit_load_float(ctx, value, 0);
        if (!value_is_float64(value)) {
            emit_word(ctx, 0x1E22C000u); /* fcvt d0, s0 */
        }
        return;
    }
    if (KrtTokenIntegerBits(value->value_type) > 0) {
        if (value_is_wide(value)) {
            emit_wide_to_float(ctx, value, true);
            emit_gp_to_fp(ctx, 0, 0, true);
        } else {
            emit_load_value(ctx, value, 0);
            emit_word(ctx, KrtTokenIsUnsigned(value->value_type) ? 0x9E630000u : 0x9E620000u); /* ucvtf/scvtf d0, x0 */
        }
        return;
    }
    KRT_WARNING("ARM64 DOUBLE_TO_STRING expects a floating-point operand in %s",
                ctx->current_function ? ctx->current_function->name : "?");
    emit_load_value(ctx, value, 9);
    emit_gp_to_fp(ctx, 9, 0, true);
}

static void emit_float_to_wide(Arm64Context* ctx, bool is64) {
    if (!is64) {
        emit_word(ctx, 0x1E22C000u); /* fcvt d0, s0 */
    }
    emit_fp_to_gp(ctx, 0, 0, true);
    emit_word(ctx, 0x937FFC09u); /* asr x9, x0, #63 */
    /* Left-align the 53-bit significand in x1:x0, then truncate by shifting
     * right by 127 - (exponent - 1023). Like the x86 backend, return zero
     * for magnitudes below 1 or at least 2^128, including non-finite values. */
    emit_word(ctx, 0xD374F802u); /* ubfx x2, x0, #52, #11 */
    emit_load_imm(ctx, 3, 1150, true);
    emit_word(ctx, 0xCB020062u); /* sub x2, x3, x2 */
    emit_word(ctx, 0xD375D001u); /* lsl x1, x0, #11 */
    emit_word(ctx, 0xB2410021u); /* orr x1, x1, #0x8000000000000000 */
    emit_word(ctx, 0xCB0203E3u); /* neg x3, x2 */
    emit_word(ctx, 0x9AC32024u); /* lsl x4, x1, x3 */
    emit_word(ctx, 0xF100005Fu); /* cmp x2, #0 */
    emit_word(ctx, 0x9A8403E4u); /* csel x4, xzr, x4, eq */
    emit_word(ctx, 0x9AC22421u); /* lsr x1, x1, x2 */
    emit_word(ctx, 0xF101005Fu); /* cmp x2, #64 */
    emit_word(ctx, 0x9A842020u); /* csel x0, x1, x4, hs */
    emit_word(ctx, 0x9A8123E1u); /* csel x1, xzr, x1, hs */
    emit_word(ctx, 0xF102005Fu); /* cmp x2, #128 */
    emit_word(ctx, 0x9A8023E0u); /* csel x0, xzr, x0, hs */
    emit_apply_sign(ctx, 0, 9);
}

static void emit_conversion(Arm64Context* ctx, KrtIRInst* inst) {
    KrtIRValue* src = &inst->operands[0];
    KrtTokenType type = inst->result.value_type;
    bool from_float = is_float_type(src->value_type);
    bool to_float = is_float_type(type);
    if (type == TOKEN_BOOL) {
        emit_truth_value(ctx, src);
        emit_word(ctx, 0xF100001Fu); /* cmp x0, #0 */
        emit_word(ctx, 0x9A9F07E0u); /* cset x0, ne */
    } else if (from_float) {
        emit_load_float(ctx, src, 0);
        if (to_float) {
            if (src->value_type != type) {
                emit_word(ctx, value_is_float64(src) ? 0x1E624000u : 0x1E22C000u); /* fcvt */
            }
            emit_store_float_result(ctx, inst, 0);
            return;
        }
        /* FCVTZS saturates at 64 bits, losing low bits before narrowing. */
        emit_float_to_wide(ctx, value_is_float64(src));
        emit_normalize(ctx, type, 0);
    } else if (to_float && value_is_wide(src)) {
        emit_wide_to_float(ctx, src, type == TOKEN_FLOAT64);
    } else if (to_float) {
        emit_load_value(ctx, src, 0);
        uint32_t op = type == TOKEN_FLOAT64 ? 0x9E620000u : 0x9E220000u; /* scvtf */
        emit_word(ctx, op | (KrtTokenIsUnsigned(src->value_type) ? (1u << 16) : 0u));
        emit_store_float_result(ctx, inst, 0);
        return;
    } else {
        emit_load_as(ctx, src, 0, type);
    }
    emit_store_result(ctx, inst, 0);
}

static void emit_wide_division(Arm64Context* ctx, bool is_unsigned, bool remainder) {
    if (!is_unsigned) {
        emit_word(ctx, 0x937FFC29u); /* asr x9, x1, #63 */
        emit_word(ctx, 0x937FFC6Au); /* asr x10, x3, #63 */
        emit_apply_sign(ctx, 0, 9);
        emit_apply_sign(ctx, 2, 10);
        if (!remainder) {
            emit_word(ctx, 0xCA0A0129u); /* eor x9, x9, x10 */
        }
    }
    /* Shift the dividend out of x1:x0 into x5:x4 and the quotient back into x1:x0.
     * Each successful trial subtraction supplies the low quotient bit via carry. */
    emit_word(ctx, 0xAA1F03E4u); /* mov x4, xzr */
    emit_word(ctx, 0xAA1F03E5u); /* mov x5, xzr */
    emit_load_imm(ctx, 8, 128, true);
    uint32_t loop = kro_get_code_offset(ctx->writer);
    emit_word(ctx, 0xAB000000u); /* adds x0, x0, x0 */
    emit_word(ctx, 0xBA010021u); /* adcs x1, x1, x1 */
    emit_word(ctx, 0xBA040084u); /* adcs x4, x4, x4 */
    emit_word(ctx, 0x9A0500A5u); /* adc x5, x5, x5 */
    emit_word(ctx, 0xEB020086u); /* subs x6, x4, x2 */
    emit_word(ctx, 0xFA0300A7u); /* sbcs x7, x5, x3 */
    emit_word(ctx, 0x9A8420C4u); /* csel x4, x6, x4, hs */
    emit_word(ctx, 0x9A8520E5u); /* csel x5, x7, x5, hs */
    emit_word(ctx, 0x9A1F0000u); /* adc x0, x0, xzr */
    emit_word(ctx, 0xF1000508u); /* subs x8, x8, #1 */
    uint32_t branch = kro_get_code_offset(ctx->writer);
    emit_word(ctx, 0x54000001u); /* b.ne loop */
    emit_branch_at(ctx, branch, 0x54000001u, loop);
    if (remainder) {
        emit_word(ctx, 0xAA0403E0u); /* mov x0, x4 */
        emit_word(ctx, 0xAA0503E1u); /* mov x1, x5 */
    } else {
        /* Match the scalar sdiv/udiv result for a zero divisor. */
        emit_word(ctx, 0xAA03004Bu); /* orr x11, x2, x3 */
        emit_word(ctx, 0xF100017Fu); /* cmp x11, #0 */
        emit_word(ctx, 0x9A8003E0u); /* csel x0, xzr, x0, eq */
        emit_word(ctx, 0x9A8103E1u); /* csel x1, xzr, x1, eq */
    }
    if (!is_unsigned) {
        emit_apply_sign(ctx, 0, 9);
    }
}

/* Low 128 bits of a pair product. The destination may alias either source. */
static void emit_wide_mul(Arm64Context* ctx, int dlo, int dhi, int alo, int ahi, int blo, int bhi, int tlo, int thi) {
    emit_binary_reg(ctx, 0x9B007C00u, tlo, alo, bhi); /* mul tlo, alo, bhi */
    emit_binary_reg(ctx, 0x9BC07C00u, thi, alo, blo); /* umulh thi, alo, blo */
    emit_binary_reg(ctx, 0x9B007C00u, dhi, ahi, blo); /* mul dhi, ahi, blo */
    emit_binary_reg(ctx, 0x8B000000u, dhi, dhi, tlo); /* add dhi, dhi, tlo */
    emit_binary_reg(ctx, 0x8B000000u, dhi, dhi, thi); /* add dhi, dhi, thi */
    emit_binary_reg(ctx, 0x9B007C00u, dlo, alo, blo); /* mul dlo, alo, blo */
}

static void emit_integer_binary(Arm64Context* ctx, KrtIRInst* inst) {
    KrtTokenType type = inst->result.value_type;
    bool wide = value_is_wide(&inst->result);
    emit_load_as(ctx, &inst->operands[0], 0, type);
    emit_load_as(ctx, &inst->operands[1], 2, type);
    switch (inst->opcode) {
    case KRT_IR_ADD:
        emit_word(ctx, 0xAB020000u); /* adds x0, x0, x2 */
        if (wide) {
            emit_word(ctx, 0x9A030021u); /* adc x1, x1, x3 */
        }
        break;
    case KRT_IR_SUB:
        emit_word(ctx, 0xEB020000u); /* subs x0, x0, x2 */
        if (wide) {
            emit_word(ctx, 0xDA030021u); /* sbc x1, x1, x3 */
        }
        break;
    case KRT_IR_MUL:
        if (wide) {
            emit_word(ctx, 0x9B037C04u); /* mul x4, x0, x3 */
            emit_word(ctx, 0x9BC27C05u); /* umulh x5, x0, x2 */
            emit_word(ctx, 0x9B021021u); /* madd x1, x1, x2, x4 */
            emit_word(ctx, 0x8B050021u); /* add x1, x1, x5 */
        }
        emit_word(ctx, 0x9B027C00u); /* mul x0, x0, x2 */
        break;
    case KRT_IR_DIV:
    case KRT_IR_MOD:
        if (wide) {
            emit_wide_division(ctx, KrtTokenIsUnsigned(type), inst->opcode == KRT_IR_MOD);
        } else {
            emit_binary_reg(ctx, KrtTokenIsUnsigned(type) ? 0x9AC00800u : 0x9AC00C00u, 1, 0, 2);
            if (inst->opcode == KRT_IR_MOD) {
                emit_word(ctx, 0x9B028020u); /* msub x0, x1, x2, x0 */
            } else {
                emit_word(ctx, 0xAA0103E0u); /* mov x0, x1 */
            }
        }
        break;
    default: {
        uint32_t op =
            inst->opcode == KRT_IR_AND ? 0x8A000000u : (inst->opcode == KRT_IR_OR ? 0xAA000000u : 0xCA000000u);
        emit_binary_reg(ctx, op, 0, 0, 2);
        if (wide) {
            emit_binary_reg(ctx, op, 1, 1, 3);
        }
        break;
    }
    }
    emit_store_result(ctx, inst, 0);
}

static void emit_shift(Arm64Context* ctx, KrtIRInst* inst) {
    bool left = inst->opcode == KRT_IR_LSHIFT;
    bool arithmetic = !left && !KrtTokenIsUnsigned(inst->result.value_type);
    bool wide = value_is_wide(&inst->result);
    emit_load_as(ctx, &inst->operands[0], 0, inst->result.value_type);
    if (value_is_wide(&inst->operands[1])) {
        emit_load_pair(ctx, &inst->operands[1], 2);
        emit_word(ctx, 0xF100007Fu); /* cmp x3, #0 */
        emit_word(ctx, 0xDA9F0042u); /* csinv x2, x2, xzr, eq */
    } else {
        emit_load_value(ctx, &inst->operands[1], 2);
    }
    if (arithmetic) {
        emit_word(ctx, wide ? 0x937FFC25u : 0x937FFC05u); /* asr x5, x1/x0, #63 */
    } else {
        emit_word(ctx, 0xAA1F03E5u); /* mov x5, xzr */
    }

    /* Variable shifts use only six bits of the amount. Combine words for 1..63,
     * then select the shifted source word for 64..127 and the fill for larger counts. */
    if (wide) {
        emit_word(ctx, 0xCB0203E3u);                      /* neg x3, x2 */
        emit_word(ctx, 0xF100005Fu);                      /* cmp x2, #0 */
        emit_word(ctx, left ? 0x9AC32404u : 0x9AC32024u); /* lsr x4, x0, x3 / lsl x4, x1, x3 */
        emit_word(ctx, 0x9A8403E4u);                      /* csel x4, xzr, x4, eq */
        if (left) {
            emit_word(ctx, 0x9AC22021u); /* lsl x1, x1, x2 */
            emit_word(ctx, 0xAA040021u); /* orr x1, x1, x4 */
            emit_word(ctx, 0x9AC22000u); /* lsl x0, x0, x2 */
            emit_word(ctx, 0xF101005Fu); /* cmp x2, #64 */
            emit_word(ctx, 0x9A812001u); /* csel x1, x0, x1, hs */
            emit_word(ctx, 0x9A8023E0u); /* csel x0, xzr, x0, hs */
        } else {
            emit_word(ctx, 0x9AC22400u);                            /* lsr x0, x0, x2 */
            emit_word(ctx, 0xAA040000u);                            /* orr x0, x0, x4 */
            emit_word(ctx, arithmetic ? 0x9AC22821u : 0x9AC22421u); /* asr/lsr x1, x1, x2 */
            emit_word(ctx, 0xF101005Fu);                            /* cmp x2, #64 */
            emit_word(ctx, 0x9A802020u);                            /* csel x0, x1, x0, hs */
            emit_word(ctx, 0x9A8120A1u);                            /* csel x1, x5, x1, hs */
        }
        emit_word(ctx, 0xF102005Fu); /* cmp x2, #128 */
        emit_word(ctx, 0x9A8120A1u); /* csel x1, x5, x1, hs */
    } else {
        emit_word(ctx, left ? 0x9AC22000u : (arithmetic ? 0x9AC22800u : 0x9AC22400u));
        emit_word(ctx, 0xF101005Fu); /* cmp x2, #64 */
    }
    emit_word(ctx, 0x9A8020A0u); /* csel x0, x5, x0, hs */
    emit_store_result(ctx, inst, 0);
}

static bool emit_float_operands(Arm64Context* ctx, KrtIRInst* inst) {
    bool is64 = value_is_float64(&inst->operands[0]) || value_is_float64(&inst->operands[1]);
    for (int i = 0; i < 2; i++) {
        emit_load_float(ctx, &inst->operands[i], i);
        if (is64 && !value_is_float64(&inst->operands[i])) {
            emit_word(ctx, 0x1E22C000u | ((uint32_t)i << 5) | (uint32_t)i); /* fcvt Dn, Sn */
        }
    }
    return is64;
}

static void emit_float_remainder(Arm64Context* ctx, KrtIRInst* inst) {
    if (!emit_float_operands(ctx, inst)) {
        emit_word(ctx, 0x1E22C000u); /* fcvt d0, s0 */
        emit_word(ctx, 0x1E22C021u); /* fcvt d1, s1 */
    }
    /* Reduce by powers of two of |y|, avoiding a rounded or overflowing
     * quotient. Every subtraction is exact because d4 <= d2 < 2*d4.
     * Branches are relative to this fixed sequence, from d0,d1 to d0. */
    static const uint32_t code[] = {
        0x1E60C002u, /* fabs d2, d0 */
        0x1E60C023u, /* fabs d3, d1 */
        0x1E632040u, /* fcmp d2, d3 */
        0x54000384u, /* b.mi done (also finite x % infinite y) */
        0x54000326u, /* b.vs invalid (NaN) */
        0x1E602068u, /* fcmp d3, #0 */
        0x540002E0u, /* b.eq invalid */
        0x1E623844u, /* fsub d4, d2, d2 */
        0x1E602088u, /* fcmp d4, #0 */
        0x54000286u, /* b.vs invalid (infinite x) */
        0x1E604064u, /* fmov d4, d3 */
        0x1E6C1006u, /* fmov d6, #0.5 */
        0x1E642885u, /* scale: fadd d5, d4, d4 */
        0x1E6220A0u, /* fcmp d5, d2 */
        0x5400006Cu, /* b.gt reduce */
        0x1E6040A4u, /* fmov d4, d5 */
        0x17FFFFFCu, /* b scale */
        0x1E642040u, /* reduce: fcmp d2, d4 */
        0x54000044u, /* b.mi less */
        0x1E643842u, /* fsub d2, d2, d4 */
        0x1E632080u, /* less: fcmp d4, d3 */
        0x54000060u, /* b.eq sign */
        0x1E660884u, /* fmul d4, d4, d6 */
        0x17FFFFFAu, /* b reduce */
        0x9E660000u, /* sign: fmov x0, d0 */
        0x1E604040u, /* fmov d0, d2 */
        0xB6F800A0u, /* tbz x0, #63, done */
        0x1E614000u, /* fneg d0, d0 */
        0x14000003u, /* b done */
        0x9E6703E0u, /* invalid: fmov d0, xzr */
        0x1E601800u, /* fdiv d0, d0, d0 */
    };
    for (size_t i = 0; i < sizeof(code) / sizeof(code[0]); ++i) {
        emit_word(ctx, code[i]);
    }
    if (!value_is_float64(&inst->result)) {
        emit_word(ctx, 0x1E624000u); /* fcvt s0, d0 */
    }
    emit_store_float_result(ctx, inst, 0);
}

static void emit_stackalloc(Arm64Context* ctx, KrtIRInst* inst) {
    /* Reject overflow before changing sp. Use the same trap as invalid x86 stack allocations. */
    if (value_is_wide(&inst->operands[0])) {
        emit_load_pair(ctx, &inst->operands[0], 0);
        emit_word(ctx, 0xB4000041u); /* cbz x1, +8 */
        emit_word(ctx, 0);           /* udf #0 */
    } else {
        emit_load_value(ctx, &inst->operands[0], 0);
    }
    emit_load_value(ctx, &inst->operands[1], 1);
    emit_word(ctx, 0x9BC17C02u); /* umulh x2, x0, x1 */
    emit_word(ctx, 0x9B017C00u); /* mul x0, x0, x1 */
    emit_word(ctx, 0xB4000042u); /* cbz x2, +8 */
    emit_word(ctx, 0);
    emit_word(ctx, 0xB1003C00u); /* adds x0, x0, #15 */
    emit_word(ctx, 0x54000043u); /* b.lo +8 */
    emit_word(ctx, 0);
    emit_word(ctx, 0xB6F80040u); /* tbz x0, #63, +8 */
    emit_word(ctx, 0);
    emit_word(ctx, 0x927CEC00u); /* and x0, x0, #-16 */

    /* Touch each page so large requests cannot skip the stack guard. */
    emit_word(ctx, 0xF140041Fu); /* cmp x0, #4096 */
    emit_word(ctx, 0x540000A3u); /* b.lo +20 */
    emit_word(ctx, 0xD14007FFu); /* sub sp, sp, #4096 */
    emit_word(ctx, 0xF94003FFu); /* ldr xzr, [sp] */
    emit_word(ctx, 0xD1400400u); /* sub x0, x0, #4096 */
    emit_word(ctx, 0x17FFFFFBu); /* b -20 */
    emit_word(ctx, 0xCB2063FFu); /* sub sp, sp, x0 */
    emit_word(ctx, 0x910003E0u); /* mov x0, sp */
    emit_store_result(ctx, inst, 0);
}

static void emit_function_body(Arm64Context* ctx, KrtIRFunction* func) {
    for (KrtIRBasicBlock* block = func->entry_block; block; block = block->next) {
        record_block_start(ctx, block);
        for (KrtIRInst* inst = block->first_inst; inst; inst = inst->next) {
            switch (inst->opcode) {
            case KRT_IR_NOP:
                break;
            case KRT_IR_COPY:
            case KRT_IR_IMM:
            case KRT_IR_CAST:
                if (inst->operand_count >= 1) {
                    emit_conversion(ctx, inst);
                } else {
                    arm64_fail(ctx, "conversion requires an operand");
                }
                break;
            case KRT_IR_ADD:
            case KRT_IR_SUB:
            case KRT_IR_MUL:
            case KRT_IR_DIV:
            case KRT_IR_MOD:
            case KRT_IR_AND:
            case KRT_IR_OR:
            case KRT_IR_XOR:
                if (inst->operand_count >= 2) {
                    emit_integer_binary(ctx, inst);
                } else {
                    arm64_fail(ctx, "integer binary operation requires two operands");
                }
                break;
            case KRT_IR_LSHIFT:
            case KRT_IR_RSHIFT:
                if (inst->operand_count >= 2) {
                    emit_shift(ctx, inst);
                } else {
                    arm64_fail(ctx, "shift requires two operands");
                }
                break;
            case KRT_IR_LT:
            case KRT_IR_GT:
            case KRT_IR_EQ:
            case KRT_IR_LE:
            case KRT_IR_GE:
            case KRT_IR_NE:
                emit_comparison(ctx, inst);
                break;
            case KRT_IR_FMOD:
                if (inst->operand_count >= 2) {
                    emit_float_remainder(ctx, inst);
                } else {
                    arm64_fail(ctx, "FMOD requires two operands");
                }
                break;
            case KRT_IR_FADD:
            case KRT_IR_FSUB:
            case KRT_IR_FMUL:
            case KRT_IR_FDIV: {
                if (inst->operand_count < 2) {
                    arm64_fail(ctx, "floating-point operation requires two operands");
                    break;
                }
                bool is64 = emit_float_operands(ctx, inst);
                uint32_t base;
                if (inst->opcode == KRT_IR_FADD) {
                    base = is64 ? 0x1E602800u : 0x1E202800u;
                } else if (inst->opcode == KRT_IR_FSUB) {
                    base = is64 ? 0x1E603800u : 0x1E203800u;
                } else if (inst->opcode == KRT_IR_FMUL) {
                    base = is64 ? 0x1E600800u : 0x1E200800u;
                } else {
                    base = is64 ? 0x1E601800u : 0x1E201800u;
                }
                emit_word(ctx, base | (1u << 16)); /* sd0 = sd0 <op> sd1 */
                if (is64 != value_is_float64(&inst->result)) {
                    /* convert the operation precision to the result precision */
                    emit_word(ctx, is64 ? 0x1E624000u : 0x1E22C000u); /* fcvt */
                }
                emit_store_float_result(ctx, inst, 0);
                break;
            }
            case KRT_IR_FEQ:
            case KRT_IR_FNE:
            case KRT_IR_FLT:
            case KRT_IR_FLE:
            case KRT_IR_FGT:
            case KRT_IR_FGE: {
                if (inst->operand_count < 2) {
                    arm64_fail(ctx, "floating-point comparison requires two operands");
                    break;
                }
                bool is64 = emit_float_operands(ctx, inst);
                emit_word(ctx, (is64 ? 0x1E602000u : 0x1E202000u) | (1u << 16)); /* fcmp sd0, sd1 */
                uint32_t cond;
                switch (inst->opcode) {
                case KRT_IR_FEQ:
                    cond = COND_EQ;
                    break;
                case KRT_IR_FNE:
                    cond = COND_NE;
                    break;
                case KRT_IR_FLT:
                    cond = COND_MI;
                    break;
                case KRT_IR_FLE:
                    cond = COND_LS;
                    break;
                case KRT_IR_FGT:
                    cond = COND_GT;
                    break;
                default:
                    cond = COND_GE;
                    break;
                }
                emit_word(ctx, 0x1A9F07E0u | (((cond ^ 1) & 0xF) << 12)); /* cset w0, cond */
                emit_store_result(ctx, inst, 0);
                break;
            }
            case KRT_IR_JUMP: {
                if (block->succ_count > 0 && block->succs[0] != block->next) {
                    add_fixup(ctx, 0, 0, block->succs[0]->id, NULL);
                    emit_word(ctx, 0x14000000u); /* b */
                }
                break;
            }
            case KRT_IR_BRANCH: {
                if (inst->operand_count < 1 || block->succ_count < 2) {
                    arm64_fail(ctx, "BRANCH requires a condition and two successors");
                    break;
                }
                emit_truth_value(ctx, &inst->operands[0]);
                if (block->succs[0] == block->next) {
                    add_fixup(ctx, 2, 0, block->succs[1]->id, NULL);
                    emit_word(ctx, 0xB4000000u); /* cbz x0 */
                } else {
                    add_fixup(ctx, 3, 0, block->succs[0]->id, NULL);
                    emit_word(ctx, 0xB5000000u); /* cbnz x0 */
                    if (block->succs[1] != block->next) {
                        add_fixup(ctx, 0, 0, block->succs[1]->id, NULL);
                        emit_word(ctx, 0x14000000u); /* b */
                    }
                }
                break;
            }
            case KRT_IR_CALL:
            case KRT_IR_CALL_INDIRECT:
                emit_call(ctx, inst);
                break;
            case KRT_IR_STACKALLOC:
                if (inst->operand_count >= 2) {
                    emit_stackalloc(ctx, inst);
                } else {
                    arm64_fail(ctx, "STACKALLOC requires two operands");
                }
                break;
            case KRT_IR_POW: {
                if (inst->operand_count < 2) {
                    arm64_fail(ctx, "POW requires two operands");
                    break;
                }
                KrtTokenType type = inst->result.value_type;
                bool wide = value_is_wide(&inst->result);
                bool is64 = value_is_64(&inst->result);
                bool signed_exp = !KrtTokenIsUnsigned(inst->operands[1].value_type);
                uint32_t mul_base = is64 ? 0x9B007C00u : 0x1B007C00u;
                emit_load_as(ctx, &inst->operands[0], 0, type); /* base: x0 (x0:x1) */
                emit_load_pair(ctx, &inst->operands[1], 2);     /* exponent: x2:x3 */
                emit_load_imm(ctx, 4, 1, true);                 /* accumulator */
                if (wide) {
                    emit_load_imm(ctx, 5, 0, true);
                }
                uint32_t lt_offset = 0;
                if (signed_exp) {
                    emit_word(ctx, 0xF100007Fu); /* cmp x3, #0 */
                    lt_offset = kro_get_code_offset(ctx->writer);
                    emit_word(ctx, 0x5400000Bu); /* b.lt done: exponent <= 0 yields 1 */
                }
                emit_word(ctx, 0xAA030049u); /* orr x9, x2, x3 */
                uint32_t zero_offset = kro_get_code_offset(ctx->writer);
                emit_word(ctx, 0xB4000009u); /* cbz x9, done */
                uint32_t loop_start = kro_get_code_offset(ctx->writer);
                uint32_t tbz_offset = kro_get_code_offset(ctx->writer);
                emit_word(ctx, 0x36000002u); /* tbz x2, #0, skip */
                if (wide) {
                    emit_wide_mul(ctx, 4, 5, 4, 5, 0, 1, 6, 7); /* acc *= base */
                } else {
                    emit_binary_reg(ctx, mul_base, 4, 4, 0); /* mul x4, x4, x0 */
                }
                uint32_t skip_offset = kro_get_code_offset(ctx->writer);
                emit_word(ctx, 0x93C30443u); /* extr x3, x2, x3, #1 */
                emit_word(ctx, 0xD341FC42u); /* lsr x2, x2, #1 */
                emit_word(ctx, 0xAA030049u); /* orr x9, x2, x3 */
                uint32_t loop_zero_offset = kro_get_code_offset(ctx->writer);
                emit_word(ctx, 0xB4000009u); /* cbz x9, done */
                if (wide) {
                    emit_wide_mul(ctx, 0, 1, 0, 1, 0, 1, 6, 7); /* base *= base */
                } else {
                    emit_binary_reg(ctx, mul_base, 0, 0, 0); /* mul x0, x0, x0 */
                }
                uint32_t back_offset = kro_get_code_offset(ctx->writer);
                emit_word(ctx, 0x14000000u); /* b loop_start */
                uint32_t done_offset = kro_get_code_offset(ctx->writer);
                if (signed_exp) {
                    emit_branch_at(ctx, lt_offset, 0x5400000Bu, done_offset);
                }
                emit_branch_at(ctx, zero_offset, 0xB4000009u, done_offset);
                emit_branch_at(ctx, tbz_offset, 0x36000002u, skip_offset);
                emit_branch_at(ctx, loop_zero_offset, 0xB4000009u, done_offset);
                emit_branch_at(ctx, back_offset, 0x14000000u, loop_start);
                emit_word(ctx, 0xAA0403E0u); /* mov x0, x4 */
                if (wide) {
                    emit_word(ctx, 0xAA0503E1u); /* mov x1, x5 */
                }
                emit_store_result(ctx, inst, 0);
                break;
            }
            case KRT_IR_STRCAT: {
                /* Same contract as the X86 backend: the runtime provides it. */
                if (inst->operand_count < 2) {
                    arm64_fail(ctx, "STRCAT requires two operands");
                    break;
                }
                emit_load_value(ctx, &inst->operands[0], 0);
                emit_load_value(ctx, &inst->operands[1], 1);
                if (emit_runtime_call(ctx, "KrtStringConcat")) {
                    emit_store_result(ctx, inst, 0);
                }
                break;
            }
            case KRT_IR_INT_TO_STRING: {
                if (inst->operand_count < 1) {
                    arm64_fail(ctx, "INT_TO_STRING requires an operand");
                    break;
                }
                if (is_float_type(inst->operands[0].value_type)) {
                    KRT_WARNING("ARM64 INT_TO_STRING expects an integer operand in %s",
                                ctx->current_function ? ctx->current_function->name : "?");
                }
                emit_load_value(ctx, &inst->operands[0], 0);
                if (emit_runtime_call(ctx, "KrtIntToString")) {
                    emit_store_result(ctx, inst, 0);
                }
                break;
            }
            case KRT_IR_DOUBLE_TO_STRING: {
                if (inst->operand_count < 1) {
                    arm64_fail(ctx, "DOUBLE_TO_STRING requires an operand");
                    break;
                }
                emit_double_value(ctx, &inst->operands[0]);
                if (emit_runtime_call(ctx, "KrtDoubleToString")) {
                    emit_store_result(ctx, inst, 0);
                }
                break;
            }
            case KRT_IR_PHI:
                ctx->failed = true;
                KrtError("ARM64 backend: SSA phi nodes are not produced by this backend");
                break;
            case KRT_IR_RETURN:
                if (inst->operand_count >= 1 && is_float_type(inst->operands[0].value_type)) {
                    emit_load_float(ctx, &inst->operands[0], 0);
                } else if (inst->operand_count >= 1) {
                    emit_load_as(ctx, &inst->operands[0], 0, func->return_type);
                } else {
                    emit_load_imm(ctx, 0, 0, true);
                }
                emit_return_sequence(ctx);
                break;
            case KRT_IR_ADDRESS_OF: {
                if (inst->operand_count < 1) {
                    arm64_fail(ctx, "ADDRESS_OF requires an operand");
                    break;
                }
                int slot = value_slot(ctx, &inst->operands[0]);
                if (slot >= 0) {
                    emit_slot_address(ctx, slot);
                } else if (inst->operands[0].type == KRT_IR_VALUE_VAR) {
                    emit_symbol_address(ctx, inst->operands[0].data.name, 0);
                } else {
                    arm64_fail(ctx, "ADDRESS_OF operand has no addressable storage");
                    break;
                }
                emit_store_result(ctx, inst, 0);
                break;
            }
            case KRT_IR_LOADPTR: {
                if (inst->operand_count < 1) {
                    arm64_fail(ctx, "LOADPTR requires an address operand");
                    break;
                }
                emit_load_value(ctx, &inst->operands[0], 0);
                if (inst->operand_count >= 2) {
                    emit_load_value(ctx, &inst->operands[1], 1);
                    emit_word(ctx, 0x8B010000u); /* add x0, x0, x1 */
                }
                int size = instruction_value_size(inst, 2, 8);
                if (size == 16) {
                    emit_word(ctx, 0xA9400400u); /* ldp x0, x1, [x0] */
                } else {
                    emit_load_indirect(ctx, 0, size);
                }
                emit_store_result(ctx, inst, 0);
                break;
            }
            case KRT_IR_STOREPTR:
            case KRT_IR_ARRAY_STORE: {
                if (inst->operand_count < 3) {
                    arm64_fail(ctx, "STORE requires three operands");
                    break;
                }
                int size = instruction_value_size(inst, 3, 8);
                emit_load_value(ctx, &inst->operands[0], 0);
                emit_load_value(ctx, &inst->operands[1], 1);
                if (inst->opcode == KRT_IR_ARRAY_STORE && size > 1) {
                    emit_load_imm(ctx, 2, (uint32_t)size, true);
                    emit_binary_reg(ctx, 0x9B007C00u, 1, 2, 1); /* x1 = x1 * size */
                }
                emit_word(ctx, 0x8B010000u); /* add x0, x0, x1 */
                if (size == 16) {
                    emit_load_pair(ctx, &inst->operands[2], 2);
                    emit_word(ctx, 0xA9000C02u); /* stp x2, x3, [x0] */
                } else {
                    emit_load_value(ctx, &inst->operands[2], 2);
                    emit_store_indirect(ctx, 0, 2, size);
                }
                break;
            }
            case KRT_IR_SYSCALL: {
                if (inst->operand_count < 1) {
                    arm64_fail(ctx, "SYSCALL requires a number operand");
                    break;
                }
                uint32_t number = 0;
                uint64_t resolved = 0;
                bool has_number = false;
                if (inst->operands[0].type == KRT_IR_VALUE_IMM) {
                    number = arm64_syscall_number((uint32_t)(int64_t)inst->operands[0].data.imm);
                    has_number = true;
                } else if (inst->operands[0].type == KRT_IR_VALUE_INTEGER) {
                    number = arm64_syscall_number((uint32_t)inst->operands[0].data.integer);
                    has_number = true;
                } else if (ctx->current_function &&
                           resolve_const_count(ctx->current_function, &inst->operands[0], &resolved)) {
                    number = arm64_syscall_number((uint32_t)resolved);
                    has_number = true;
                }
                if (has_number) {
                    emit_load_imm(ctx, 8, number, true);
                } else {
                    emit_load_value(ctx, &inst->operands[0], 8);
                    /* The number is a runtime value (e.g. the stdlib wraps it in
                     * a parameter), so translate it inline. */
                    for (size_t i = 0; i < SYSCALL_MAP_COUNT; i++) {
                        uint32_t from = g_syscall_map[i][0];
                        uint32_t to = g_syscall_map[i][1];
                        emit_word(ctx, 0xF100001Fu | ((uint32_t)from << 10) | (8u << 5)); /* cmp x8, #from */
                        emit_load_imm(ctx, 9, to, true);                                  /* movz/movk x9, #to */
                        emit_word(ctx, 0x9A800000u | (8u << 16) | (9u << 5) | 8u);        /* csel x8, x9, x8, eq */
                    }
                }
                for (int i = 1; i < inst->operand_count && i <= ARM64_NUM_ARG_REGS; i++) {
                    emit_load_value(ctx, &inst->operands[i], i - 1);
                }
                emit_word(ctx, 0xD4000001u); /* svc #0 */
                emit_store_result(ctx, inst, 0);
                break;
            }
            default:
                KrtError("ARM64 backend: unsupported opcode %d in %s", (int)inst->opcode,
                         ctx->current_function && ctx->current_function->name ? ctx->current_function->name : "?");
                ctx->failed = true;
                break;
            }
        }
    }
}

static void emit_arm64_setjmp(Arm64Context* ctx) {
    /* x0 = buf; x30 = return address */
    emit_word(ctx, 0xA9005013u); /* stp x19, x20, [x0, #0] */
    emit_word(ctx, 0xA9015815u); /* stp x21, x22, [x0, #16] */
    emit_word(ctx, 0xA9026017u); /* stp x23, x24, [x0, #32] */
    emit_word(ctx, 0xA9036819u); /* stp x25, x26, [x0, #48] */
    emit_word(ctx, 0xA904701Bu); /* stp x27, x28, [x0, #64] */
    emit_word(ctx, 0xA905781Du); /* stp x29, x30, [x0, #80] */
    emit_word(ctx, 0x910003E9u); /* mov x9, sp */
    emit_word(ctx, 0xF9003009u); /* str x9, [x0, #96] */
    emit_word(ctx, 0xAD03A408u); /* stp q8, q9, [x0, #112] */
    emit_word(ctx, 0xAD04AC0Au); /* stp q10, q11, [x0, #144] */
    emit_word(ctx, 0xAD05B40Cu); /* stp q12, q13, [x0, #176] */
    emit_word(ctx, 0xAD06BC0Eu); /* stp q14, q15, [x0, #208] */
    emit_word(ctx, 0x52800000u); /* mov x0, #0 */
    emit_word(ctx, 0xD65F03C0u); /* ret */
}

static void emit_arm64_longjmp(Arm64Context* ctx) {
    /* x0 = buf, x1 = value */
    emit_word(ctx, 0xA9405013u); /* ldp x19, x20, [x0, #0] */
    emit_word(ctx, 0xA9415815u); /* ldp x21, x22, [x0, #16] */
    emit_word(ctx, 0xA9426017u); /* ldp x23, x24, [x0, #32] */
    emit_word(ctx, 0xA9436819u); /* ldp x25, x26, [x0, #48] */
    emit_word(ctx, 0xA944701Bu); /* ldp x27, x28, [x0, #64] */
    emit_word(ctx, 0xA945781Du); /* ldp x29, x30, [x0, #80] */
    emit_word(ctx, 0xF9403009u); /* ldr x9, [x0, #96] */
    emit_word(ctx, 0x9100013Fu); /* mov sp, x9 */
    emit_word(ctx, 0xAD43A408u); /* ldp q8, q9, [x0, #112] */
    emit_word(ctx, 0xAD44AC0Au); /* ldp q10, q11, [x0, #144] */
    emit_word(ctx, 0xAD45B40Cu); /* ldp q12, q13, [x0, #176] */
    emit_word(ctx, 0xAD46BC0Eu); /* ldp q14, q15, [x0, #208] */
    emit_word(ctx, 0x52800020u); /* mov x0, #1 */
    emit_word(ctx, 0xF100003Fu); /* cmp x1, #0 */
    emit_word(ctx, 0x9A801020u); /* csel x0, x1, x0, ne */
    emit_word(ctx, 0xD61F03C0u); /* br x30 */
}

static void emit_function(Arm64Context* ctx, KrtIRFunction* func) {
    if (func && func->name && strcmp(func->name, "__krt_setjmp") == 0) {
        emit_arm64_setjmp(ctx);
        return;
    }
    if (func && func->name && strcmp(func->name, "__krt_longjmp") == 0) {
        emit_arm64_longjmp(ctx);
        return;
    }

    ctx->current_function = func;
    ctx->fixup_count = 0;
    plan_frame(ctx, func);
    if (ctx->failed) {
        return;
    }
    emit_sp_adjust(ctx, (uint32_t)frame_size(ctx) - 16, true);
    emit_word(ctx, 0xA9BF7BFDu); /* stp x29, x30, [sp, #-16]! */
    emit_word(ctx, 0x910003FDu); /* mov x29, sp */
    emit_parameters(ctx, func);
    if (ctx->failed) {
        return;
    }
    emit_function_body(ctx, func);
    if (ctx->failed) {
        return;
    }
    patch_fixups(ctx);

    emit_load_imm(ctx, 0, 0, true);
    emit_return_sequence(ctx);
}

bool KrtArm64Generate(FILE* output_file, const char* output_filename, KrtIRModule* module) {
    (void)output_file;
    if (!module) {
        return false;
    }

    Arm64Context* ctx = (Arm64Context*)KRT_CALLOC(1, sizeof(Arm64Context));
    if (!ctx) {
        return false;
    }
    ctx->module = module;
    if (!output_filename) {
        output_filename = "output.kro";
    }
    /* Symbol prefix derived from the output file name, sanitised. */
    {
        const char* base = output_filename;
        for (const char* p = output_filename; *p; p++) {
            if (*p == '/' || *p == '\\') {
                base = p + 1;
            }
        }
        int w = 0;
        if (!*base || (*base >= '0' && *base <= '9')) {
            ctx->sym_prefix[w++] = '_';
        }
        for (const char* p = base; *p && w < (int)sizeof(ctx->sym_prefix) - 1; p++) {
            char c = *p;
            bool safe = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
            ctx->sym_prefix[w++] = safe ? c : '_';
        }
        ctx->sym_prefix[w] = '\0';
    }
    ctx->writer = kro_writer_create(KRO_ARCH_ARM64);
    if (!ctx->writer) {
        KRT_FREE(ctx);
        return false;
    }

    for (int i = 0; i < module->global_count; i++) {
        KrtIRGlobal* global = &module->globals[i];
        if (!global || !global->name) {
            continue;
        }

        uint32_t data_offset = kro_get_data_offset(ctx->writer);
        KrtUInt128 init_value = KrtIrGlobalInitialBits(global);
        kro_write_data(ctx->writer, &init_value, KrtTokenIntegerBits(global->type) > 64 ? 16 : 8);
        if (kro_add_symbol(ctx->writer, global->name, KRO_SYM_OBJECT, KRO_BIND_GLOBAL, KRO_SEC_DATA, data_offset) < 0) {
            arm64_fail(ctx, "symbol table limit exceeded");
            break;
        }
    }

    /* Materialise string constants into .rodata and give each one a symbol. */
    if (!ctx->failed && module->string_const_count > 0 && module->string_constants) {
        ctx->string_const_sym_indices = (int32_t*)KRT_MALLOC(module->string_const_count * sizeof(int32_t));
        if (!ctx->string_const_sym_indices) {
            kro_writer_destroy(ctx->writer);
            KRT_FREE(ctx);
            return false;
        }
        ctx->string_const_count = module->string_const_count;
        for (int i = 0; i < module->string_const_count; i++) {
            const char* text = module->string_constants[i];
            ctx->string_const_sym_indices[i] = -1;
            if (!text) {
                continue;
            }
            uint32_t offset = kro_get_rodata_offset(ctx->writer);
            kro_write_rodata(ctx->writer, text, (uint32_t)strlen(text) + 1);
            char name[96];
            string_const_symbol_name(ctx, i, name, sizeof(name));
            int sym = kro_add_symbol(ctx->writer, name, KRO_SYM_OBJECT, KRO_BIND_LOCAL, KRO_SEC_RODATA, offset);
            if (sym < 0) {
                arm64_fail(ctx, "symbol table limit exceeded");
                break;
            }
            ctx->string_const_sym_indices[i] = sym;
        }
    }

    if (!ctx->failed) {
        for (KrtIRFunction* func = module->functions; func; func = func->next) {
            if (!func->name) {
                arm64_fail(ctx, "function is missing a name");
                break;
            }
            if (kro_add_symbol(ctx->writer, func->name, KRO_SYM_FUNC, KRO_BIND_GLOBAL, KRO_SEC_TEXT,
                               kro_get_code_offset(ctx->writer)) < 0) {
                arm64_fail(ctx, "symbol table limit exceeded");
                break;
            }
        }
    }
    if (ctx->failed) {
        KRT_FREE(ctx->string_const_sym_indices);
        kro_writer_destroy(ctx->writer);
        KRT_FREE(ctx);
        return false;
    }

    kro_set_code_offset(ctx->writer, 0);

    for (KrtIRFunction* func = module->functions; func; func = func->next) {
        while (kro_get_code_offset(ctx->writer) & 15) {
            emit_word(ctx, ARM64_NOP);
        }
        uint32_t actual = kro_get_code_offset(ctx->writer);
        int sym = kro_find_symbol(ctx->writer, func->name);
        if (sym >= 0) {
            kro_update_symbol_value(ctx->writer, sym, actual);
        }
        if (ctx->func_count >= ARM64_MAX_FUNCS) {
            arm64_fail(ctx, "function table limit exceeded");
            break;
        }
        ctx->funcs[ctx->func_count].name = func->name;
        ctx->funcs[ctx->func_count].offset = actual;
        ctx->func_count++;
        emit_function(ctx, func);
        if (ctx->failed) {
            break;
        }
    }

    {
        static const char* const entry_names[] = {"_KrtMainEntry", "main", "_ZN4MainEv"};
        for (size_t i = 0; i < sizeof(entry_names) / sizeof(entry_names[0]); i++) {
            uint32_t offset = find_func_offset(ctx, entry_names[i]);
            if (offset != 0xFFFFFFFFu) {
                ctx->entry_func_offset = offset;
                ctx->has_entry_func = true;
                break;
            }
        }
    }

    if (ctx->has_entry_func && !ctx->failed) {
        while (kro_get_code_offset(ctx->writer) & 3) {
            emit_word(ctx, ARM64_NOP);
        }
        uint32_t start_offset = kro_get_code_offset(ctx->writer);
        if (kro_add_symbol(ctx->writer, "_start", KRO_SYM_FUNC, KRO_BIND_GLOBAL, KRO_SEC_TEXT, start_offset) < 0) {
            arm64_fail(ctx, "symbol table limit exceeded");
        } else if (!kro_set_entry_point(ctx->writer, start_offset)) {
            arm64_fail(ctx, "cannot set entry point");
        } else {
            emit_word(ctx, 0xF94003E0u); /* ldr x0, [sp]: argc */
            emit_word(ctx, 0x910023E1u); /* add x1, sp, #8: argv */
            uint32_t bl_pc = kro_get_code_offset(ctx->writer);
            int64_t distance = (int64_t)ctx->entry_func_offset - (int64_t)bl_pc;
            emit_word(ctx, 0x94000000u | ((uint32_t)((distance >> 2) & 0x03FFFFFFu)));
            emit_load_imm(ctx, 8, 93, true);
            emit_word(ctx, 0xD4000001u);
        }
    }

    bool ok = !ctx->failed && kro_write_file(ctx->writer, output_filename);
    KRT_FREE(ctx->string_const_sym_indices);
    kro_writer_destroy(ctx->writer);
    KRT_FREE(ctx);
    return ok;
}
