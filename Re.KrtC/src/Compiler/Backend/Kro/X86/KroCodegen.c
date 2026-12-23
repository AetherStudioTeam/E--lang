#include "KroCodegen.h"
#include "../../../Middle/Ir/IrSsa.h"
#include <string.h>
#include <stdio.h>

#ifdef _WIN32
#include <windows.h>
#include <io.h>
#else
#include <unistd.h>
#endif

// #define KRO_DEBUG  //如果要调试一定要打开

#define KRT_X86_RET 0xC3

#define KRT_REG_RAX 0
#define KRT_REG_RCX 1
#define KRT_REG_RDX 2
#define KRT_REG_RBX 3
#define KRT_REG_RSP 4
#define KRT_REG_RBP 5
#define KRT_REG_RSI 6
#define KRT_REG_RDI 7
#define KRT_REG_R8 8
#define KRT_REG_R9 9
#define KRT_REG_R10 10
#define KRT_REG_R11 11
#define KRT_REG_R12 12
#define KRT_REG_R13 13
#define KRT_REG_R14 14
#define KRT_REG_R15 15

static const int g_packed_regs[KRT_KRO_PACKED_REG_COUNT] = {KRT_REG_RBX, KRT_REG_R12, KRT_REG_R13, KRT_REG_R14,
                                                            KRT_REG_R15};

#ifndef _WIN32
static const int g_arg_regs[] = {KRT_REG_RDI, KRT_REG_RSI, KRT_REG_RDX, KRT_REG_RCX, KRT_REG_R8, KRT_REG_R9};
static const int g_syscall_arg_regs[] = {KRT_REG_RDI, KRT_REG_RSI, KRT_REG_RDX, KRT_REG_R10, KRT_REG_R8, KRT_REG_R9};
static const int g_arg_reg_count = 6;
static const int g_syscall_arg_reg_count = 6;
#define KRT_KRO_SHADOW_SPACE_SIZE 0
#else
static const int g_arg_regs[] = {KRT_REG_RCX, KRT_REG_RDX, KRT_REG_R8, KRT_REG_R9};
static const int g_syscall_arg_regs[] = {KRT_REG_RCX, KRT_REG_RDX, KRT_REG_R8, KRT_REG_R9};
static const int g_arg_reg_count = 4;
static const int g_syscall_arg_reg_count = 4;
#define KRT_KRO_SHADOW_SPACE_SIZE 32
#endif

static bool kro_module_has_mangled_main(KrtIRModule* module) {
    if (!module) {
        return false;
    }
    KrtIRFunction* f = module->functions;
    while (f) {
        if (f->name && strcmp(f->name, "_KrtMainEntry") == 0) {
            return true;
        }
        f = f->next;
    }
    return false;
}

static bool is_entry_point_function(const char* name, bool has_mangled_main) {
    if (!name) {
        return false;
    }
    if (strcmp(name, "_KrtMainEntry") == 0) {
        return true;
    }
    if (strcmp(name, "main") == 0 && !has_mangled_main) {
        return true;
    }
    return false;
}

static void emit_byte(KROCodegenContext* ctx, uint8_t byte);
static void emit_u32(KROCodegenContext* ctx, uint32_t value);
static int alloc_temp_slot(KROCodegenContext* ctx, int temp_index);
static void emit_normalize_pair(KROCodegenContext* ctx, KrtTokenType type, int low, int high);
static void emit_store_value(KROCodegenContext* ctx, KrtIRValue* dest);
static void emit_reg_op(KROCodegenContext* ctx, uint8_t opcode, int dst, int src);
static void emit_load_packed_field(KROCodegenContext* ctx, const KROPackedField* field, bool is_unsigned,
                                   int target_reg);
static void emit_store_packed_field(KROCodegenContext* ctx, const KROPackedField* field, int source_reg);
static void emit_extend_scalar(KROCodegenContext* ctx, int bits, bool is_unsigned, int src, int dst);
static void emit_normalize_bool(KROCodegenContext* ctx, int reg);
static void plan_tail_calls(KROCodegenContext* ctx, KrtIRFunction* func);

static KROLocalVar* find_or_alloc_local_var(KROCodegenContext* ctx, const char* name) {
    if (!ctx || !name) {
        return NULL;
    }

    for (int i = 0; i < KRT_KRO_MAX_LOCAL_VARS && i < ctx->local_var_count; i++) {
        if (strcmp(ctx->local_vars[i].name, name) == 0) {
            return &ctx->local_vars[i];
        }
    }

    if (ctx->local_var_count >= KRT_KRO_MAX_LOCAL_VARS) {
        return NULL;
    }

    KROLocalVar* var = &ctx->local_vars[ctx->local_var_count];
    memset(var, 0, sizeof(*var));
    var->name = name;
    ctx->current_stack_offset += 16;
    var->stack_offset = ctx->current_stack_offset;
    var->allocated = 1;
    ctx->local_var_count++;

    return var;
}

static KROLocalVar* find_local_var(KROCodegenContext* ctx, const char* name) {
    if (!ctx || !name) {
        return NULL;
    }

    for (int i = 0; i < KRT_KRO_MAX_LOCAL_VARS && i < ctx->local_var_count; i++) {
        if (strcmp(ctx->local_vars[i].name, name) == 0) {
            return &ctx->local_vars[i];
        }
    }
    return NULL;
}

static void emit_store_to_stack(KROCodegenContext* ctx, int offset, int src_reg) {
    emit_byte(ctx, 0x48 | (src_reg >= 8 ? 0x04 : 0));
    emit_byte(ctx, 0x89);
    bool compact = offset >= -127 && offset <= 128;
    emit_byte(ctx, (compact ? 0x45 : 0x85) | ((src_reg & 0x7) << 3));
    if (compact) {
        emit_byte(ctx, (uint8_t)(-offset));
    } else {
        emit_u32(ctx, (uint32_t)(-offset));
    }
}

static void emit_load_from_stack(KROCodegenContext* ctx, int offset, int dst_reg) {
    emit_byte(ctx, 0x48 | (dst_reg >= 8 ? 0x04 : 0));
    emit_byte(ctx, 0x8B);
    bool compact = offset >= -127 && offset <= 128;
    emit_byte(ctx, (compact ? 0x45 : 0x85) | ((dst_reg & 0x7) << 3));
    if (compact) {
        emit_byte(ctx, (uint8_t)(-offset));
    } else {
        emit_u32(ctx, (uint32_t)(-offset));
    }
}

/* rsp-relative slots are used for per-call argument staging. */
static void emit_store_to_rsp(KROCodegenContext* ctx, int offset, int src_reg) {
    emit_byte(ctx, 0x48 | (src_reg >= 8 ? 0x04 : 0));
    emit_byte(ctx, 0x89);
    emit_byte(ctx, 0x84 | ((src_reg & 0x7) << 3));
    emit_byte(ctx, 0x24);
    emit_u32(ctx, (uint32_t)offset);
}

static void emit_load_from_rsp(KROCodegenContext* ctx, int offset, int dst_reg) {
    emit_byte(ctx, 0x48 | (dst_reg >= 8 ? 0x04 : 0));
    emit_byte(ctx, 0x8B);
    emit_byte(ctx, 0x84 | ((dst_reg & 0x7) << 3));
    emit_byte(ctx, 0x24);
    emit_u32(ctx, (uint32_t)offset);
}

static void emit_byte(KROCodegenContext* ctx, uint8_t byte) {
    uint8_t data = byte;
    kro_write_code(ctx->writer, &data, 1);
}

static void emit_bytes(KROCodegenContext* ctx, const uint8_t* data, uint32_t size) {
    kro_write_code(ctx->writer, data, size);
}

static void emit_u32(KROCodegenContext* ctx, uint32_t value) {
    kro_write_code(ctx->writer, &value, 4);
}

static void emit_u64(KROCodegenContext* ctx, uint64_t value) {
    kro_write_code(ctx->writer, &value, 8);
}

static void emit_load_imm64_to_reg(KROCodegenContext* ctx, uint64_t value, int reg) {
    if (value == 0) {
        if (reg >= 8) {
            emit_byte(ctx, 0x45);
        }
        emit_byte(ctx, 0x31);
        emit_byte(ctx, 0xC0 | ((reg & 7) << 3) | (reg & 7));
        return;
    }
    if (value <= UINT32_MAX) {
        if (reg >= 8) {
            emit_byte(ctx, 0x41);
        }
        emit_byte(ctx, 0xB8 + (reg & 7));
        emit_u32(ctx, (uint32_t)value);
        return;
    }
    if (reg < 8) {

        emit_byte(ctx, 0x48);
        emit_byte(ctx, 0xB8 + reg);
        emit_u64(ctx, value);
    } else {

        emit_byte(ctx, 0x49);
        emit_byte(ctx, 0xB8 + (reg - 8));
        emit_u64(ctx, value);
    }
}

static void emit_load_string_addr_to_reg(KROCodegenContext* ctx, int32_t sym_idx, int reg) {
    if (sym_idx < 0) {
        KrtError("KRO codegen: invalid symbol index %d", sym_idx);
        ctx->failed = true;
        return;
    }

    if (reg < 8) {
        emit_byte(ctx, 0x48);
        emit_byte(ctx, 0xB8 + reg);
    } else {
        emit_byte(ctx, 0x49);
        emit_byte(ctx, 0xB8 + (reg - 8));
    }

    uint32_t offset = kro_get_code_offset(ctx->writer);
    emit_u64(ctx, 0);

    kro_add_reloc(ctx->writer, KRO_SEC_TEXT, offset, sym_idx, KRO_RELOC_ABS64, 0);
}

static void emit_move_reg_to_reg(KROCodegenContext* ctx, int src_reg, int dst_reg) {
    if (src_reg == dst_reg) {
        return;
    }
    emit_byte(ctx, 0x48 | (src_reg >= 8 ? 0x04 : 0) | (dst_reg >= 8 ? 0x01 : 0));
    emit_byte(ctx, 0x89);
    emit_byte(ctx, 0xC0 | ((src_reg & 0x7) << 3) | (dst_reg & 0x7));
}

static void emit_store_temp_result(KROCodegenContext* ctx, KrtIRInst* inst, int reg) {
    if (!ctx || !inst || inst->result.type != KRT_IR_VALUE_TEMP) {
        return;
    }
    emit_move_reg_to_reg(ctx, reg, KRT_REG_RAX);
    emit_store_value(ctx, &inst->result);
}

static void make_block_symbol_name(KROCodegenContext* ctx, KrtIRBasicBlock* block, char* buffer, size_t buffer_size) {
    uint32_t function_hash = 2166136261u;
    const char* function_name = ctx ? ctx->current_function_name : NULL;
    while (function_name && *function_name) {
        function_hash ^= (uint8_t)*function_name++;
        function_hash *= 16777619u;
    }
    snprintf(buffer, buffer_size, "__krt_bb_%08x_%d", function_hash, block ? block->id : -1);
}

static int find_block_symbol(KROCodegenContext* ctx, KrtIRBasicBlock* block) {
    char name[64];
    make_block_symbol_name(ctx, block, name, sizeof(name));
    return kro_find_symbol(ctx->writer, name);
}

static void emit_jump_to_block(KROCodegenContext* ctx, KrtIRBasicBlock* target) {
    int sym_idx = find_block_symbol(ctx, target);
    if (sym_idx < 0) {
        KrtError("KRO codegen: missing symbol for jump target block");
        ctx->failed = true;
        return;
    }
    emit_byte(ctx, 0xE9);
    uint32_t reloc_offset = kro_get_code_offset(ctx->writer);
    emit_u32(ctx, 0);
    kro_add_reloc(ctx->writer, KRO_SEC_TEXT, reloc_offset, sym_idx, KRO_RELOC_PC32, 0);
}

static void emit_cond_jump_to_block(KROCodegenContext* ctx, uint8_t condition, KrtIRBasicBlock* target) {
    int sym_idx = find_block_symbol(ctx, target);
    if (sym_idx < 0) {
        KrtError("KRO codegen: missing symbol for conditional jump target block");
        ctx->failed = true;
        return;
    }
    emit_byte(ctx, 0x0F);
    emit_byte(ctx, condition);
    uint32_t reloc_offset = kro_get_code_offset(ctx->writer);
    emit_u32(ctx, 0);
    kro_add_reloc(ctx->writer, KRO_SEC_TEXT, reloc_offset, sym_idx, KRO_RELOC_PC32, 0);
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

static void emit_load_indirect(KROCodegenContext* ctx, int address_reg, int target_reg, int size) {
    if (address_reg != KRT_REG_RAX || target_reg != KRT_REG_RAX) {
        emit_move_reg_to_reg(ctx, address_reg, KRT_REG_RAX);
    }
    switch (size) {
    case 1:
        emit_bytes(ctx, (const uint8_t*)"\x0F\xB6\x00", 3);
        break;
    case 2:
        emit_bytes(ctx, (const uint8_t*)"\x0F\xB7\x00", 3);
        break;
    case 4:
        emit_bytes(ctx, (const uint8_t*)"\x8B\x00", 2);
        break;
    default:
        emit_bytes(ctx, (const uint8_t*)"\x48\x8B\x00", 3);
        break;
    }
    if (target_reg != KRT_REG_RAX) {
        emit_move_reg_to_reg(ctx, KRT_REG_RAX, target_reg);
    }
}

static void emit_store_indirect(KROCodegenContext* ctx, int address_reg, int value_reg, int size) {
    if (value_reg == KRT_REG_RAX && address_reg != KRT_REG_RAX) {
        if (address_reg == KRT_REG_RDX) {
            emit_move_reg_to_reg(ctx, address_reg, KRT_REG_R10);
            emit_move_reg_to_reg(ctx, value_reg, KRT_REG_RDX);
            emit_move_reg_to_reg(ctx, KRT_REG_R10, KRT_REG_RAX);
        } else {
            emit_move_reg_to_reg(ctx, value_reg, KRT_REG_RDX);
            emit_move_reg_to_reg(ctx, address_reg, KRT_REG_RAX);
        }
    } else {
        if (address_reg != KRT_REG_RAX) {
            emit_move_reg_to_reg(ctx, address_reg, KRT_REG_RAX);
        }
        if (value_reg != KRT_REG_RDX) {
            emit_move_reg_to_reg(ctx, value_reg, KRT_REG_RDX);
        }
    }
    switch (size) {
    case 1:
        emit_bytes(ctx, (const uint8_t*)"\x88\x10", 2);
        break;
    case 2:
        emit_bytes(ctx, (const uint8_t*)"\x66\x89\x10", 3);
        break;
    case 4:
        emit_bytes(ctx, (const uint8_t*)"\x89\x10", 2);
        break;
    default:
        emit_bytes(ctx, (const uint8_t*)"\x48\x89\x10", 3);
        break;
    }
}

static void emit_function_prologue(KROCodegenContext* ctx, int stack_size) {

    emit_byte(ctx, 0x55);

    emit_bytes(ctx, (const uint8_t*)"\x48\x89\xE5", 3);

    if (stack_size > 0 && stack_size <= 127) {
        emit_bytes(ctx, (const uint8_t*)"\x48\x83\xEC", 3);
        emit_byte(ctx, (uint8_t)stack_size);
    } else if (stack_size > 0) {
        emit_bytes(ctx, (const uint8_t*)"\x48\x81\xEC", 3);
        emit_u32(ctx, (uint32_t)stack_size);
    }
    for (int i = 0; i < KRT_KRO_PACKED_REG_COUNT; i++) {
        if (!ctx->packed_reg_bits[i]) {
            continue;
        }
        emit_store_to_stack(ctx, ctx->packed_reg_save_offsets[i], g_packed_regs[i]);
        if (ctx->packed_reg_needs_zero[i]) {
            emit_reg_op(ctx, 0x31, g_packed_regs[i], g_packed_regs[i]);
        }
    }
}

static void emit_function_epilogue(KROCodegenContext* ctx) {
    for (int i = 0; i < KRT_KRO_PACKED_REG_COUNT; i++) {
        if (ctx->packed_reg_bits[i]) {
            emit_load_from_stack(ctx, ctx->packed_reg_save_offsets[i], g_packed_regs[i]);
        }
    }
    emit_bytes(ctx, (const uint8_t*)"\x48\x89\xEC", 3);

    emit_byte(ctx, 0x5D);

    emit_byte(ctx, KRT_X86_RET);
}

static void emit_load_imm64(KROCodegenContext* ctx, uint64_t value) {
    emit_load_imm64_to_reg(ctx, value, KRT_REG_RAX);
}

static uint64_t encode_integer_immediate(double value) {
    int64_t signed_value = (int64_t)value;
    uint64_t encoded = 0;
    memcpy(&encoded, &signed_value, sizeof(encoded));
    return encoded;
}

static void emit_call_external(KROCodegenContext* ctx, const char* func_name) {
    if (!ctx || !func_name) {
        return;
    }

    int32_t sym_idx = kro_find_symbol(ctx->writer, func_name);
    if (sym_idx < 0) {
#ifdef _WIN32
        if (strcmp(func_name, "puts") == 0) {
            sym_idx = kro_add_import_symbol(ctx->writer, "puts", "msvcrt.dll");
        } else if (strcmp(func_name, "Console__Write") == 0 || strcmp(func_name, "Console__WriteLine") == 0) {
            sym_idx = kro_add_import_symbol(ctx->writer, "printf", "msvcrt.dll");
        } else if (strcmp(func_name, "Console__ReadLine") == 0) {
            sym_idx = kro_add_import_symbol(ctx->writer, "fgets", "msvcrt.dll");
        } else if (strcmp(func_name, "malloc") == 0) {
            sym_idx = kro_add_import_symbol(ctx->writer, "malloc", "msvcrt.dll");
        } else if (strcmp(func_name, "free") == 0) {
            sym_idx = kro_add_import_symbol(ctx->writer, "free", "msvcrt.dll");
        } else if (strcmp(func_name, "memcpy") == 0) {
            sym_idx = kro_add_import_symbol(ctx->writer, "memcpy", "msvcrt.dll");
        } else if (strcmp(func_name, "ExitProcess") == 0) {
            sym_idx = kro_add_import_symbol(ctx->writer, "ExitProcess", "kernel32.dll");
        } else {
            sym_idx = kro_add_undefined_symbol(ctx->writer, func_name);
        }
#else
        if (strcmp(func_name, "puts") == 0) {
            sym_idx = kro_add_import_symbol(ctx->writer, "puts", "libc.so.6");
        } else if (strcmp(func_name, "Console__Write") == 0 || strcmp(func_name, "Console__WriteLine") == 0) {
            sym_idx = kro_add_import_symbol(ctx->writer, "printf", "libc.so.6");
        } else if (strcmp(func_name, "Console__ReadLine") == 0) {
            sym_idx = kro_add_import_symbol(ctx->writer, "fgets", "libc.so.6");
        } else if (strcmp(func_name, "malloc") == 0) {
            sym_idx = kro_add_import_symbol(ctx->writer, "malloc", "libc.so.6");
        } else if (strcmp(func_name, "free") == 0) {
            sym_idx = kro_add_import_symbol(ctx->writer, "free", "libc.so.6");
        } else if (strcmp(func_name, "memcpy") == 0) {
            sym_idx = kro_add_import_symbol(ctx->writer, "memcpy", "libc.so.6");
        } else {
            sym_idx = kro_add_undefined_symbol(ctx->writer, func_name);
        }
#endif
    }

    if (sym_idx < 0) {
        KrtError("KRO codegen: unable to create symbol for external call '%s'", func_name);
        ctx->failed = true;
        return;
    }

    emit_byte(ctx, 0x48);
    emit_byte(ctx, 0xB8);
    uint32_t reloc_offset = kro_get_code_offset(ctx->writer);
    emit_u64(ctx, 0);
    emit_byte(ctx, 0xFF);
    emit_byte(ctx, 0xD0);

    kro_add_reloc(ctx->writer, KRO_SEC_TEXT, reloc_offset, sym_idx, KRO_RELOC_ABS64, 0);
}

static void emit_call_local(KROCodegenContext* ctx, const char* func_name) {
    if (!ctx || !func_name) {
        return;
    }

    int32_t sym_idx = kro_find_symbol(ctx->writer, func_name);

    if (sym_idx < 0) {
        sym_idx = kro_add_undefined_symbol(ctx->writer, func_name);
    }

    if (sym_idx < 0) {
        KrtError("KRO codegen: unable to create symbol for local call '%s'", func_name);
        ctx->failed = true;
        return;
    }

    uint32_t call_offset = kro_get_code_offset(ctx->writer);

    emit_byte(ctx, 0xE8);
    emit_u32(ctx, 0);

    kro_add_reloc(ctx->writer, KRO_SEC_TEXT, call_offset + 1, sym_idx, KRO_RELOC_PC32, 0);
}

static void release_temporary_storage(KROCodegenContext* ctx) {
    KRT_FREE(ctx->temp_slots);
    KRT_FREE(ctx->temp_index);
    ctx->temp_slots = NULL;
    ctx->temp_index = NULL;
    ctx->temp_slot_count = ctx->temp_slot_capacity = ctx->temp_index_size = 0;
}

static bool prepare_temporary_storage(KROCodegenContext* ctx, KrtIRFunction* func) {
    size_t references = 0;
    for (KrtIRBasicBlock* block = func->entry_block; block; block = block->next) {
        for (KrtIRInst* inst = block->first_inst; inst; inst = inst->next) {
            references += inst->result.type == KRT_IR_VALUE_TEMP;
            for (int operand = 0; operand < inst->operand_count; operand++) {
                references += inst->operands[operand].type == KRT_IR_VALUE_TEMP;
            }
            if (references > KRT_KRO_MAX_TEMP_STORAGE) {
                return false;
            }
        }
    }
    if (!references) {
        references = 1;
    }
    release_temporary_storage(ctx);
    int index_size = 2;
    while ((size_t)index_size < references * 2) {
        index_size *= 2;
    }
    ctx->temp_slots = KRT_CALLOC(references, sizeof(*ctx->temp_slots));
    ctx->temp_index = KRT_CALLOC(index_size, sizeof(*ctx->temp_index));
    if (!ctx->temp_slots || !ctx->temp_index) {
        release_temporary_storage(ctx);
        return false;
    }
    ctx->temp_slot_capacity = (int)references;
    ctx->temp_index_size = index_size;
    return true;
}

static KROTempSlot* find_temp_location(KROCodegenContext* ctx, int temp_index) {
    unsigned bucket = (unsigned)temp_index * 2654435761u & (ctx->temp_index_size - 1);
    while (ctx->temp_index[bucket]) {
        KROTempSlot* slot = &ctx->temp_slots[ctx->temp_index[bucket] - 1];
        if (slot->temp_index == temp_index) {
            return slot;
        }
        bucket = (bucket + 1) & (ctx->temp_index_size - 1);
    }
    return NULL;
}

static KROTempSlot* create_temp_location(KROCodegenContext* ctx, int temp_index) {
    KROTempSlot* slot = find_temp_location(ctx, temp_index);
    if (slot) {
        return slot;
    }
    if (ctx->temp_slot_count >= ctx->temp_slot_capacity) {
        return NULL;
    }
    int index = ctx->temp_slot_count++;
    slot = &ctx->temp_slots[index];
    memset(slot, 0, sizeof(*slot));
    slot->temp_index = temp_index;
    slot->valid = 1;
    slot->reg_low = slot->reg_high = -1;
    slot->first_position = -1;
    slot->last_position = -1;
    unsigned bucket = (unsigned)temp_index * 2654435761u & (ctx->temp_index_size - 1);
    while (ctx->temp_index[bucket]) {
        bucket = (bucket + 1) & (ctx->temp_index_size - 1);
    }
    ctx->temp_index[bucket] = index + 1;
    return slot;
}

static int find_temp_slot(KROCodegenContext* ctx, int temp_index) {
    KROTempSlot* slot = find_temp_location(ctx, temp_index);
    return slot ? slot->stack_offset : -1;
}

static int alloc_temp_slot(KROCodegenContext* ctx, int temp_index) {
    KROTempSlot* slot = create_temp_location(ctx, temp_index);
    if (!slot) {
        return -1;
    }
    if (!slot->stack_offset && slot->reg_low < 0) {
        ctx->current_stack_offset += 16;
        slot->stack_offset = ctx->current_stack_offset;
    }
    return slot->stack_offset;
}

/* Expression floats use doubles; float32 addressable storage uses IEEE binary32. */
static void emit_float32_conversion(KROCodegenContext* ctx, int reg, bool encode) {
    emit_byte(ctx, 0x66);
    emit_byte(ctx, 0x48 | (reg >= 8 ? 1 : 0));
    emit_bytes(ctx, (const uint8_t*)"\x0F\x6E", 2);
    emit_byte(ctx, 0xC0 | (reg & 7));
    emit_byte(ctx, encode ? 0xF2 : 0xF3);
    emit_bytes(ctx, (const uint8_t*)"\x0F\x5A\xC0", 3);
    emit_byte(ctx, 0x66);
    emit_byte(ctx, 0x48 | (reg >= 8 ? 1 : 0));
    emit_bytes(ctx, (const uint8_t*)"\x0F\x7E", 2);
    emit_byte(ctx, 0xC0 | (reg & 7));
}

static void emit_load_value_to_reg(KROCodegenContext* ctx, KrtIRValue* value, int target_reg) {
    if (!ctx || !value) {
        return;
    }

    switch (value->type) {
    case KRT_IR_VALUE_VOID:
        emit_load_imm64_to_reg(ctx, 0, target_reg);
        break;
    case KRT_IR_VALUE_INTEGER:
        emit_load_imm64_to_reg(ctx, (uint64_t)value->data.integer, target_reg);
        break;
    case KRT_IR_VALUE_IMM:
        emit_load_imm64_to_reg(ctx, encode_integer_immediate(value->data.imm), target_reg);
        break;
    case KRT_IR_VALUE_IMM_F: {
        /* 双精度立即数: 按 IEEE754 位型装入 GP 寄存器, 供 SSE 指令按 xmm 解释 */
        uint64_t bits;
        memcpy(&bits, &value->data.imm, sizeof(bits));
        emit_load_imm64_to_reg(ctx, (int64_t)bits, target_reg);
        break;
    }
    case KRT_IR_VALUE_VAR: {
        KROLocalVar* local_var = find_local_var(ctx, value->data.name);
        if (local_var && local_var->allocated) {
            if (local_var->packed.bit_width && KrtTokenIntegerBits(local_var->type) <= 64) {
                emit_load_packed_field(ctx, &local_var->packed, KrtTokenIsUnsigned(local_var->type), target_reg);
            } else {
                emit_load_from_stack(ctx, local_var->stack_offset, target_reg);
                if (local_var->type == TOKEN_FLOAT32) {
                    emit_float32_conversion(ctx, target_reg, false);
                }
                if (local_var->type == TOKEN_BOOL) {
                    emit_normalize_bool(ctx, target_reg);
                } else if (local_var->type == TOKEN_CHAR) {
                    emit_extend_scalar(ctx, 8, true, target_reg, target_reg);
                } else {
                    int bits = KrtTokenIntegerBits(local_var->type);
                    if (local_var->address_taken && bits && bits < 64) {
                        emit_extend_scalar(ctx, bits, KrtTokenIsUnsigned(local_var->type), target_reg, target_reg);
                    }
                }
            }
        } else {
            int sym_idx = kro_find_symbol(ctx->writer, value->data.name);
            if (sym_idx >= 0) {
                emit_byte(ctx, 0x48 | (target_reg >= 8 ? 0x04 : 0));
                emit_byte(ctx, 0x8B);
                emit_byte(ctx, 0x05 + ((target_reg & 0x7) << 3));
                uint32_t reloc_offset = kro_get_code_offset(ctx->writer);
                emit_u32(ctx, 0);
                kro_add_reloc(ctx->writer, KRO_SEC_TEXT, reloc_offset, sym_idx, KRO_RELOC_PC32, 0);
                if (value->value_type == TOKEN_FLOAT32) {
                    emit_float32_conversion(ctx, target_reg, false);
                }
                if (value->value_type == TOKEN_BOOL) {
                    emit_normalize_bool(ctx, target_reg);
                } else if (value->value_type == TOKEN_CHAR) {
                    emit_extend_scalar(ctx, 8, true, target_reg, target_reg);
                } else {
                    int bits = KrtTokenIntegerBits(value->value_type);
                    if (bits && bits < 64) {
                        emit_extend_scalar(ctx, bits, KrtTokenIsUnsigned(value->value_type), target_reg, target_reg);
                    }
                }
            } else {
                local_var = find_or_alloc_local_var(ctx, value->data.name);
                if (local_var) {
                    emit_load_from_stack(ctx, local_var->stack_offset, target_reg);
                } else {
                    KrtError("KRO load VAR: cannot allocate local variable slot for '%s'", value->data.name);
                    ctx->failed = true;
                }
            }
        }
        break;
    }
    case KRT_IR_VALUE_TEMP: {
        KROTempSlot* slot = find_temp_location(ctx, value->data.index);
        if (slot && slot->reg_low >= 0) {
            emit_move_reg_to_reg(ctx, slot->reg_low, target_reg);
        } else if (slot && slot->stack_offset > 0) {
            emit_load_from_stack(ctx, slot->stack_offset, target_reg);
        }
        break;
    }
    case KRT_IR_VALUE_ARG: {
        int arg_idx = value->data.index;
        if (arg_idx >= 0 && arg_idx < ctx->current_param_count && ctx->arg_packed[arg_idx].bit_width &&
            KrtTokenIntegerBits(value->value_type) <= 64) {
            emit_load_packed_field(ctx, &ctx->arg_packed[arg_idx], KrtTokenIsUnsigned(value->value_type), target_reg);
        } else if (arg_idx >= 0 && arg_idx < ctx->current_param_count && ctx->arg_stack_offsets[arg_idx] > 0) {
            emit_load_from_stack(ctx, ctx->arg_stack_offsets[arg_idx], target_reg);
            if (value->value_type == TOKEN_FLOAT32) {
                emit_float32_conversion(ctx, target_reg, false);
            }
            if (value->value_type == TOKEN_BOOL) {
                emit_normalize_bool(ctx, target_reg);
            } else if (value->value_type == TOKEN_CHAR) {
                emit_extend_scalar(ctx, 8, true, target_reg, target_reg);
            } else {
                int bits = KrtTokenIntegerBits(value->value_type);
                if (bits && bits < 64) {
                    emit_extend_scalar(ctx, bits, KrtTokenIsUnsigned(value->value_type), target_reg, target_reg);
                }
            }
        } else if (arg_idx >= 0 && arg_idx < ctx->current_param_count && ctx->current_function &&
                   ctx->current_function->params) {
            int reg_index = 0;
            for (int i = 0; i < arg_idx; i++) {
                int words = !ctx->current_function->params[i].is_array &&
                                    KrtTokenIntegerBits(ctx->current_function->params[i].type) > 64
                                ? 2
                                : 1;
                reg_index += words;
            }
            if (reg_index < g_arg_reg_count) {
                emit_move_reg_to_reg(ctx, g_arg_regs[reg_index], target_reg);
            } else {
                KrtError("KRO load ARG: argument %d is not passed in a register", arg_idx);
                ctx->failed = true;
            }
        } else {
            KrtError("KRO load ARG: argument index %d out of range", arg_idx);
            ctx->failed = true;
        }
        break;
    }
    case KRT_IR_VALUE_FUNCTION: {
        int symbol = kro_find_symbol(ctx->writer, value->data.function_name);
        if (symbol < 0) {
            symbol =
                kro_add_symbol(ctx->writer, value->data.function_name, KRO_SYM_FUNC, KRO_BIND_GLOBAL, KRO_SEC_UNDEF, 0);
        }
        if (symbol < 0) {
            KrtError("KRO load FUNCTION: unable to create symbol for '%s'",
                     value->data.function_name ? value->data.function_name : "<null>");
            ctx->failed = true;
            break;
        }
        emit_load_string_addr_to_reg(ctx, symbol, target_reg);
        break;
    }
    case KRT_IR_VALUE_STRING_CONST: {
        int32_t sym_idx = -1;
        if (value->data.string_const_id >= 0 && ctx->string_const_sym_indices &&
            value->data.string_const_id < ctx->string_const_count) {
            sym_idx = ctx->string_const_sym_indices[value->data.string_const_id];
        }
        if (sym_idx < 0) {
            KrtError("KRO load STRING_CONST: invalid string constant id %d", value->data.string_const_id);
            ctx->failed = true;
            break;
        }
        emit_load_string_addr_to_reg(ctx, sym_idx, target_reg);
        break;
    }
    default:
        break;
    }
}

/*
 * Save values already assigned to physical registers before a call changes
 * any ABI argument register.  Returning false means the normal loader must
 * materialize the value in a later pass, after all register-backed values
 * have been preserved.
 */
static bool is_register_backed_value(KROCodegenContext* ctx, KrtIRValue* value, int words) {
    if (!ctx || !value || value->type != KRT_IR_VALUE_TEMP) {
        return false;
    }
    KROTempSlot* slot = find_temp_location(ctx, value->data.index);
    return slot && slot->reg_low >= 0 && (words == 1 || slot->reg_high >= 0);
}

static bool emit_stage_register_backed_value(KROCodegenContext* ctx, KrtIRValue* value, int words, int offset) {
    if (!is_register_backed_value(ctx, value, words)) {
        return false;
    }
    KROTempSlot* slot = find_temp_location(ctx, value->data.index);
    emit_store_to_rsp(ctx, offset, slot->reg_low);
    if (words == 2) {
        emit_store_to_rsp(ctx, offset + 8, slot->reg_high);
    }
    return true;
}

/* Sized integer loads also handle values modified through byte-pointer aliases. */
#include "KroInteger.inc"
#include "KroRegisterPacking.inc"
static void emit_tail_backedge(KROCodegenContext* ctx);
#include "KroTailCalls.inc"
#include "KroLeafReturn.inc"

static void emit_branch_targets(KROCodegenContext* ctx, uint8_t condition) {
    KrtIRBasicBlock* block = ctx->current_block;
    if (block->succs[0] == block->next) {
        emit_cond_jump_to_block(ctx, condition ^ 1, block->succs[1]);
    } else {
        emit_cond_jump_to_block(ctx, condition, block->succs[0]);
        if (block->succs[1] != block->next) {
            emit_jump_to_block(ctx, block->succs[1]);
        }
    }
}

/* FPREM uses a quotient rounded toward zero. For a large exponent gap,
 * repeat while C2 is set. Both x87 stack entries are popped on exit. */
static void emit_float_remainder(KROCodegenContext* ctx, KrtIRInst* inst) {
    emit_load_value_to_reg(ctx, &inst->operands[0], KRT_REG_RAX);
    emit_load_value_to_reg(ctx, &inst->operands[1], KRT_REG_RCX);
    emit_bytes(ctx, (const uint8_t*)"\x50\x51", 2);             /* push rax, push rcx */
    emit_bytes(ctx, (const uint8_t*)"\xDD\x04\x24", 3);         /* fld qword [rsp] */
    emit_bytes(ctx, (const uint8_t*)"\xDD\x44\x24\x08", 4);     /* fld qword [rsp+8] */
    emit_bytes(ctx, (const uint8_t*)"\xD9\xF8\xDF\xE0", 4);     /* fprem, fnstsw ax */
    emit_bytes(ctx, (const uint8_t*)"\xF6\xC4\x04\x75\xF7", 5); /* test ah,4, jnz fprem */
    emit_bytes(ctx, (const uint8_t*)"\xDD\x5C\x24\x08", 4);     /* fstp qword [rsp+8] */
    emit_bytes(ctx, (const uint8_t*)"\xDD\xD8\x59\x58", 4);     /* fstp st(0), pop rcx, pop rax */
    if (inst->result.value_type == TOKEN_FLOAT32) {
        emit_float32_conversion(ctx, KRT_REG_RAX, true);
        emit_float32_conversion(ctx, KRT_REG_RAX, false);
    }
    emit_store_temp_result(ctx, inst, KRT_REG_RAX);
}

static void emit_address_of(KROCodegenContext* ctx, KrtIRInst* inst) {
    if (inst->operand_count < 1) {
        KrtError("KRO ADDRESS_OF: missing storage operand");
        ctx->failed = true;
        return;
    }
    KrtIRValue* storage = &inst->operands[0];
    int offset = 0;
    if (storage->type == KRT_IR_VALUE_ARG) {
        if (storage->data.index < 0 || storage->data.index >= ctx->current_param_count ||
            storage->data.index >= KRT_KRO_MAX_ARGS) {
            KrtError("KRO ADDRESS_OF: argument index %d out of range", storage->data.index);
            ctx->failed = true;
            return;
        }
        offset = ctx->arg_stack_offsets[storage->data.index];
        if (offset <= 0) {
            KrtError("KRO ADDRESS_OF: argument %d has no stack storage", storage->data.index);
            ctx->failed = true;
            return;
        }
    } else if (storage->type == KRT_IR_VALUE_VAR) {
        KROLocalVar* var = find_local_var(ctx, storage->data.name);
        if (var) {
            offset = var->stack_offset;
            if (offset <= 0) {
                KrtError("KRO ADDRESS_OF: local %s has no stack storage",
                         storage->data.name ? storage->data.name : "?");
                ctx->failed = true;
                return;
            }
        } else {
            int symbol = storage->data.name ? kro_find_symbol(ctx->writer, storage->data.name) : -1;
            if (symbol < 0) {
                KrtError("KRO ADDRESS_OF: unknown symbol %s", storage->data.name ? storage->data.name : "?");
                ctx->failed = true;
                return;
            }
            emit_load_string_addr_to_reg(ctx, symbol, KRT_REG_RAX);
        }
    } else {
        KrtError("KRO ADDRESS_OF: unsupported storage operand type %d", (int)storage->type);
        ctx->failed = true;
        return;
    }
    if (offset) {
        emit_bytes(ctx, (const uint8_t*)"\x48\x8D\x85", 3); /* lea rax,[rbp-offset] */
        emit_u32(ctx, (uint32_t)-offset);
    }
    emit_store_temp_result(ctx, inst, KRT_REG_RAX);
}

static void emit_stackalloc(KROCodegenContext* ctx, KrtIRInst* inst) {
    if (inst->operand_count < 2) {
        KrtError("KRO STACKALLOC: missing operands");
        ctx->failed = true;
        return;
    }
    emit_load_value_to_reg(ctx, &inst->operands[0], KRT_REG_RAX);
    if (KrtTokenIntegerBits(inst->operands[0].value_type) > 64) {
        emit_load_high(ctx, &inst->operands[0], KRT_REG_RAX, KRT_REG_RDX);
        emit_bytes(ctx, (const uint8_t*)"\x48\x85\xD2\x74\x02\x0F\x0B", 7);
    }
    emit_load_value_to_reg(ctx, &inst->operands[1], KRT_REG_RCX);
    /* Checked byte size and alignment; reject negative/overflowing sizes. */
    emit_bytes(ctx, (const uint8_t*)"\x48\xF7\xE1\x48\x85\xD2\x74\x02\x0F\x0B", 10);
    emit_bytes(ctx, (const uint8_t*)"\x48\x83\xC0\x0F\x73\x02\x0F\x0B", 8);
    emit_bytes(ctx, (const uint8_t*)"\x48\x85\xC0\x79\x02\x0F\x0B", 7);
    emit_bytes(ctx, (const uint8_t*)"\x48\x83\xE0\xF0", 4);
    /* Probe every stack page. All permanent frame slots stay relative to rbp. */
    emit_bytes(ctx, (const uint8_t*)"\x48\x3D\x00\x10\x00\x00\x72\x13", 8);
    emit_bytes(ctx, (const uint8_t*)"\x48\x81\xEC\x00\x10\x00\x00\xF6\x04\x24\x00", 11);
    emit_bytes(ctx, (const uint8_t*)"\x48\x2D\x00\x10\x00\x00\xEB\xE5", 8);
    emit_bytes(ctx, (const uint8_t*)"\x48\x29\xC4\x48\x89\xE0", 6);
    emit_store_temp_result(ctx, inst, KRT_REG_RAX);
}

static void generate_instruction(KROCodegenContext* ctx, KrtIRInst* inst) {
    if (!ctx || !inst) {
        return;
    }
    if (ctx->optimization_level >= 3 && ctx->tail_site_count && ctx->tail_acc_opcode == KRT_IR_NOP &&
        is_deferred_tail_argument(ctx, inst)) {
        return;
    }

    switch (inst->opcode) {
    case KRT_IR_IMM:
        if (inst->operand_count >= 1) {
            emit_load_for_type(ctx, &inst->operands[0], inst->result.value_type, KRT_REG_RAX, KRT_REG_RDX);
            emit_store_value(ctx, &inst->result);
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
    case KRT_IR_LSHIFT:
    case KRT_IR_RSHIFT:
        if (inst->operand_count >= 2) {
            emit_integer_binary(ctx, inst);
        }
        break;

    case KRT_IR_LT:
    case KRT_IR_GT:
    case KRT_IR_EQ:
    case KRT_IR_LE:
    case KRT_IR_GE:
    case KRT_IR_NE:
        if (inst->operand_count >= 2) {
            emit_integer_compare(ctx, inst);
        }
        break;

    /* ---- SSE2 双精度浮点(C24) ----
         * 桥接策略: 操作数经既有机制装入 GP 寄存器, movq 进 xmm0/xmm1,
         * 标量双精度运算后 movq 回 RAX 写结果槽 —— 无需完整 SSE 分配器 */
    case KRT_IR_FMOD:
        if (inst->operand_count >= 2) {
            emit_float_remainder(ctx, inst);
        }
        break;
    case KRT_IR_FADD:
    case KRT_IR_FSUB:
    case KRT_IR_FMUL:
    case KRT_IR_FDIV: {
        if (inst->operand_count < 2) {
            break;
        }
        emit_load_value_to_reg(ctx, &inst->operands[0], KRT_REG_RAX);
        emit_load_value_to_reg(ctx, &inst->operands[1], KRT_REG_RCX);
        emit_bytes(ctx, (const uint8_t*)"\x66\x48\x0F\x6E\xC0", 5); /* movq xmm0,rax */
        emit_bytes(ctx, (const uint8_t*)"\x66\x48\x0F\x6E\xC9", 5); /* movq xmm1,rcx */
        /* Keep the expression carrier in binary64, but perform a float32
         * operation at its declared precision before the next expression. */
        bool single = inst->result.value_type == TOKEN_FLOAT32;
        if (single) {
            emit_bytes(ctx, (const uint8_t*)"\xF2\x0F\x5A\xC0", 4); /* cvtsd2ss xmm0,xmm0 */
            emit_bytes(ctx, (const uint8_t*)"\xF2\x0F\x5A\xC9", 4); /* cvtsd2ss xmm1,xmm1 */
        }
        static const uint8_t opcodes[] = {0x58, 0x5C, 0x59, 0x5E}; /* add, sub, mul, div */
        emit_byte(ctx, single ? 0xF3 : 0xF2);
        emit_byte(ctx, 0x0F);
        emit_byte(ctx, opcodes[inst->opcode - KRT_IR_FADD]);
        emit_byte(ctx, 0xC1);
        if (single) {
            emit_bytes(ctx, (const uint8_t*)"\xF3\x0F\x5A\xC0", 4); /* cvtss2sd xmm0,xmm0 */
        }
        emit_bytes(ctx, (const uint8_t*)"\x66\x48\x0F\x7E\xC0", 5); /* movq rax,xmm0 */
        emit_store_temp_result(ctx, inst, KRT_REG_RAX);
        break;
    }

    case KRT_IR_FEQ:
    case KRT_IR_FNE:
    case KRT_IR_FLT:
    case KRT_IR_FLE:
    case KRT_IR_FGT:
    case KRT_IR_FGE: {
        if (inst->operand_count < 2) {
            break;
        }
        emit_load_value_to_reg(ctx, &inst->operands[0], KRT_REG_RAX);
        emit_load_value_to_reg(ctx, &inst->operands[1], KRT_REG_RCX);
        emit_bytes(ctx, (const uint8_t*)"\x66\x48\x0F\x6E\xC0", 5); /* movq xmm0,rax */
        emit_bytes(ctx, (const uint8_t*)"\x66\x48\x0F\x6E\xC9", 5); /* movq xmm1,rcx */
        if (inst->opcode == KRT_IR_FGT || inst->opcode == KRT_IR_FGE) {
            /* GT/GE 无直接 comisd 条件: 翻转操作数后按 LT/LE 取标志 */
            emit_bytes(ctx, (const uint8_t*)"\x66\x0F\x2F\xC8", 4); /* comisd xmm1,xmm0 */
        } else {
            emit_bytes(ctx, (const uint8_t*)"\x66\x0F\x2F\xC1", 4); /* comisd xmm0,xmm1 */
        }
        /* 条件置字节 + 有序保护(NaN 时 PF=1 -> 强制假): 结果 = cc 且 !PF */
        emit_byte(ctx, 0x0F);
        switch (inst->opcode) {
        case KRT_IR_FEQ:
            emit_byte(ctx, 0x94);
            break; /* sete  (ZF)      */
        case KRT_IR_FNE:
            emit_byte(ctx, 0x95);
            break; /* setne (!ZF)     */
        case KRT_IR_FLT:
            emit_byte(ctx, 0x92);
            break; /* setb  (CF)      */
        case KRT_IR_FLE:
            emit_byte(ctx, 0x96);
            break; /* setbe (CF|ZF)   */
        case KRT_IR_FGT:
            emit_byte(ctx, 0x92);
            break; /* 翻转后 setb     */
        case KRT_IR_FGE:
            emit_byte(ctx, 0x96);
            break; /* 翻转后 setbe    */
        default:
            break;
        }
        emit_byte(ctx, 0xC0);
        if (inst->opcode == KRT_IR_FNE) {
            emit_bytes(ctx, (const uint8_t*)"\x0F\x9A\xC2\x08\xD0", 5); /* unordered is unequal */
        } else {
            emit_bytes(ctx, (const uint8_t*)"\x0F\x9B\xC2\x22\xC2", 5);
        }
        emit_bytes(ctx, (const uint8_t*)"\x48\x0F\xB6\xC0", 4); /* movzx rax,al */
        emit_store_temp_result(ctx, inst, KRT_REG_RAX);
        break;
    }

    case KRT_IR_CAST: {
        if (is_coalesced_register_copy(ctx, inst)) {
            break;
        }
        if (inst->operand_count < 1) {
            break;
        }
        emit_load_for_type(ctx, &inst->operands[0], inst->result.value_type, KRT_REG_RAX, KRT_REG_RDX);
        emit_store_value(ctx, &inst->result);
        break;
    }

    case KRT_IR_JUMP: {
        if (ctx->current_block && ctx->current_block->succ_count > 0) {
            if (ctx->current_block->succs[0] != ctx->current_block->next) {
                emit_jump_to_block(ctx, ctx->current_block->succs[0]);
            }
        }
        break;
    }

    case KRT_IR_BRANCH: {
        if (inst->operand_count < 1 || !ctx->current_block || ctx->current_block->succ_count < 2) {
            break;
        }
        emit_load_condition(ctx, &inst->operands[0]);
        emit_branch_targets(ctx, 0x85);
        break;
    }

    case KRT_IR_CALL_INDIRECT:
    case KRT_IR_CALL: {
        bool indirect = inst->opcode == KRT_IR_CALL_INDIRECT;
        if (inst->operand_count < 1 || (!indirect && inst->operands[0].type != KRT_IR_VALUE_FUNCTION)) {
            break;
        }

        const char* func_name = indirect ? "" : inst->operands[0].data.function_name;
        if (!func_name) {
            break;
        }

        if (strcmp(func_name, "KrtStorePtr") == 0 && inst->operand_count >= 4) {
            emit_load_value_to_reg(ctx, &inst->operands[1], KRT_REG_RAX); /* ptr */
            emit_load_value_to_reg(ctx, &inst->operands[2], KRT_REG_RCX); /* offset */
            if (!(inst->operands[2].type == KRT_IR_VALUE_IMM && inst->operands[2].data.imm == 0)) {
                emit_bytes(ctx, (const uint8_t*)"\x48\x01\xC8", 3); /* add rax, rcx */
            }
            emit_load_value_to_reg(ctx, &inst->operands[3], KRT_REG_RDX); /* value */
            emit_bytes(ctx, (const uint8_t*)"\x48\x89\x10", 3);           /* mov [rax], rdx */
            break;
        }
        if (strcmp(func_name, "KrtLoadPtr") == 0 && inst->operand_count >= 3) {
            emit_load_value_to_reg(ctx, &inst->operands[1], KRT_REG_RAX); /* ptr */
            emit_load_value_to_reg(ctx, &inst->operands[2], KRT_REG_RCX); /* offset */
            if (!(inst->operands[2].type == KRT_IR_VALUE_IMM && inst->operands[2].data.imm == 0)) {
                emit_bytes(ctx, (const uint8_t*)"\x48\x01\xC8", 3); /* add rax, rcx */
            }
            emit_bytes(ctx, (const uint8_t*)"\x48\x8B\x00", 3); /* mov rax, [rax] */
            emit_store_temp_result(ctx, inst, KRT_REG_RAX);
            break;
        }

        int arg_count = inst->operand_count - 1;
        int reg_index = 0, stack_words = 0, staging_words = indirect ? 1 : 0;
        for (int i = 0; i < arg_count; i++) {
            int words = KrtTokenIntegerBits(inst->operands[i + 1].value_type) > 64 ? 2 : 1;
            staging_words += words;
            if (reg_index + words <= g_arg_reg_count) {
                reg_index += words;
            } else {
                stack_words += words;
            }
        }
        int staging_offset = KRT_KRO_SHADOW_SPACE_SIZE + stack_words * 8;
        int outgoing = (staging_offset + staging_words * 8 + 15) & ~15;
        if (outgoing) {
            emit_bytes(ctx, (const uint8_t*)"\x48\x81\xEC", 3);
            emit_u32(ctx, outgoing);
        }

        /*
         * Argument locations can be the same registers that the platform ABI
         * uses for earlier arguments.  Preserve every register-backed value
         * first, then materialize the remaining values, and only afterwards
         * load the ABI registers.  This makes argument order independent of
         * register allocation.
         */
        int stage_offset = staging_offset;
        for (int i = 0; i < arg_count; i++) {
            KrtIRValue* arg = &inst->operands[i + 1];
            int words = KrtTokenIntegerBits(arg->value_type) > 64 ? 2 : 1;
            emit_stage_register_backed_value(ctx, arg, words, stage_offset);
            stage_offset += words * 8;
        }
        if (indirect) {
            emit_stage_register_backed_value(ctx, &inst->operands[0], 1, stage_offset);
        }

        stage_offset = staging_offset;
        for (int i = 0; i < arg_count; i++) {
            KrtIRValue* arg = &inst->operands[i + 1];
            int words = KrtTokenIntegerBits(arg->value_type) > 64 ? 2 : 1;
            if (!is_register_backed_value(ctx, arg, words)) {
                emit_load_pair(ctx, arg, KRT_REG_RAX, KRT_REG_RDX);
                emit_store_to_rsp(ctx, stage_offset, KRT_REG_RAX);
                if (words == 2) {
                    emit_store_to_rsp(ctx, stage_offset + 8, KRT_REG_RDX);
                }
            }
            stage_offset += words * 8;
        }
        if (indirect && !is_register_backed_value(ctx, &inst->operands[0], 1)) {
            emit_load_value_to_reg(ctx, &inst->operands[0], KRT_REG_RAX);
            emit_store_to_rsp(ctx, stage_offset, KRT_REG_RAX);
        }

        reg_index = 0;
        int stack_offset = KRT_KRO_SHADOW_SPACE_SIZE;
        stage_offset = staging_offset;
        for (int i = 0; i < arg_count; i++) {
            KrtIRValue* arg = &inst->operands[i + 1];
            int words = KrtTokenIntegerBits(arg->value_type) > 64 ? 2 : 1;
            if (reg_index + words <= g_arg_reg_count) {
                reg_index += words;
            } else {
                emit_load_from_rsp(ctx, stage_offset, KRT_REG_RAX);
                emit_store_to_rsp(ctx, stack_offset, KRT_REG_RAX);
                if (words == 2) {
                    emit_load_from_rsp(ctx, stage_offset + 8, KRT_REG_RAX);
                    emit_store_to_rsp(ctx, stack_offset + 8, KRT_REG_RAX);
                }
                stack_offset += words * 8;
            }
            stage_offset += words * 8;
        }
        reg_index = 0;
        stage_offset = staging_offset;
        for (int i = 0; i < arg_count; i++) {
            KrtIRValue* arg = &inst->operands[i + 1];
            int words = KrtTokenIntegerBits(arg->value_type) > 64 ? 2 : 1;
            if (reg_index + words <= g_arg_reg_count) {
                emit_load_from_rsp(ctx, stage_offset, g_arg_regs[reg_index]);
                if (words == 2) {
                    emit_load_from_rsp(ctx, stage_offset + 8, g_arg_regs[reg_index + 1]);
                }
                reg_index += words;
            }
            stage_offset += words * 8;
        }

        int32_t local_sym_idx = kro_find_symbol(ctx->writer, func_name);
        if (indirect) {
            emit_load_from_rsp(ctx, stage_offset, KRT_REG_R11);
            emit_bytes(ctx, (const uint8_t*)"\x41\xFF\xD3", 3); /* call r11 */
        } else if (local_sym_idx >= 0) {
            emit_call_local(ctx, func_name);
        } else {
            emit_call_external(ctx, func_name);
        }
        if (outgoing) {
            emit_bytes(ctx, (const uint8_t*)"\x48\x81\xC4", 3);
            emit_u32(ctx, outgoing);
        }
        emit_store_temp_result(ctx, inst, KRT_REG_RAX);
        break;
    }

    case KRT_IR_RETURN: {
        bool identity = inst->operand_count >= 1 && emit_tail_identity_return(ctx, &inst->operands[0]);
        if (!identity && inst->operand_count >= 1 && inst->operands[0].type != KRT_IR_VALUE_VOID) {
            KrtIRValue* ret_val = &inst->operands[0];
            KrtTokenType return_type = ctx->current_function ? ctx->current_function->return_type : ret_val->value_type;
            emit_load_for_type(ctx, ret_val, return_type, KRT_REG_RAX, KRT_REG_RDX);
        } else if (!identity) {
            emit_load_imm64(ctx, 0);
        }
        if (!identity) {
            emit_tail_accumulate(ctx, false, KRT_REG_RAX);
        }
        if (!ctx->current_block || ctx->current_block->next) {
            emit_byte(ctx, 0xE9);
            uint32_t offset = kro_get_code_offset(ctx->writer);
            emit_u32(ctx, 0);
            kro_add_reloc(ctx->writer, KRO_SEC_TEXT, offset, ctx->epilogue_symbol, KRO_RELOC_PC32, 0);
        }
        break;
    }

    case KRT_IR_STORE:
        if (inst->operand_count >= 2) {
            emit_load_for_type(ctx, &inst->operands[1], inst->operands[0].value_type, KRT_REG_RAX, KRT_REG_RDX);
            emit_store_value(ctx, &inst->operands[0]);
        }
        break;

    case KRT_IR_LOADPTR: {
        if (inst->operand_count < 1) {
            break;
        }
        emit_load_value_to_reg(ctx, &inst->operands[0], KRT_REG_RAX);
        if (inst->operand_count >= 2) {
            emit_load_value_to_reg(ctx, &inst->operands[1], KRT_REG_RCX);
            emit_bytes(ctx, (const uint8_t*)"\x48\x01\xC8", 3);
        }
        int size = instruction_value_size(inst, 2, 8);
        if (size == 16) {
            emit_bytes(ctx, (const uint8_t*)"\x48\x8B\x50\x08", 4);
        }
        emit_load_indirect(ctx, KRT_REG_RAX, KRT_REG_RAX, size);
        if (inst->result.value_type == TOKEN_FLOAT32) {
            emit_float32_conversion(ctx, KRT_REG_RAX, false);
        }
        emit_store_temp_result(ctx, inst, KRT_REG_RAX);
        break;
    }

    case KRT_IR_STOREPTR: {
        if (inst->operand_count < 3) {
            break;
        }
        emit_load_value_to_reg(ctx, &inst->operands[0], KRT_REG_RAX);
        emit_load_value_to_reg(ctx, &inst->operands[1], KRT_REG_RCX);
        emit_bytes(ctx, (const uint8_t*)"\x48\x01\xC8", 3);
        emit_load_value_to_reg(ctx, &inst->operands[2], KRT_REG_RDX);
        int size = instruction_value_size(inst, 3, 8);
        if (inst->operands[2].value_type == TOKEN_FLOAT32) {
            emit_float32_conversion(ctx, KRT_REG_RDX, true);
        }
        if (size == 16) {
            emit_load_high(ctx, &inst->operands[2], KRT_REG_RDX, KRT_REG_R8);
            emit_bytes(ctx, (const uint8_t*)"\x4C\x89\x40\x08", 4);
        }
        emit_store_indirect(ctx, KRT_REG_RAX, KRT_REG_RDX, size);
        break;
    }

    case KRT_IR_ARRAY_STORE: {
        if (inst->operand_count < 3) {
            break;
        }
        int size = instruction_value_size(inst, 3, 8);
        emit_load_value_to_reg(ctx, &inst->operands[0], KRT_REG_RAX);
        emit_load_value_to_reg(ctx, &inst->operands[1], KRT_REG_RCX);
        if (size != 1) {
            emit_bytes(ctx, (const uint8_t*)"\x48\x6B\xC9", 3);
            emit_byte(ctx, (uint8_t)size);
        }
        emit_bytes(ctx, (const uint8_t*)"\x48\x01\xC8", 3);
        emit_load_value_to_reg(ctx, &inst->operands[2], KRT_REG_RDX);
        if (inst->operands[2].value_type == TOKEN_FLOAT32) {
            emit_float32_conversion(ctx, KRT_REG_RDX, true);
        }
        if (size == 16) {
            emit_load_high(ctx, &inst->operands[2], KRT_REG_RDX, KRT_REG_R8);
            emit_bytes(ctx, (const uint8_t*)"\x4C\x89\x40\x08", 4);
        }
        emit_store_indirect(ctx, KRT_REG_RAX, KRT_REG_RDX, size);
        break;
    }

    case KRT_IR_LOAD:
        if (inst->operand_count >= 1) {
            emit_load_for_type(ctx, &inst->operands[0], inst->result.value_type, KRT_REG_RAX, KRT_REG_RDX);
            emit_store_value(ctx, &inst->result);
        }
        break;

    case KRT_IR_ADDRESS_OF:
        emit_address_of(ctx, inst);
        break;
    case KRT_IR_STACKALLOC:
        emit_stackalloc(ctx, inst);
        break;
    case KRT_IR_ALLOC: {
        if (inst->operand_count < 1) {
            break;
        }

        KrtIRValue* var = &inst->operands[0];
        if (var->type == KRT_IR_VALUE_VAR) {
            find_or_alloc_local_var(ctx, var->data.name);
        }
        break;
    }

    case KRT_IR_COPY:
        if (is_coalesced_register_copy(ctx, inst)) {
            break;
        }
        if (inst->operand_count >= 1) {
            emit_load_for_type(ctx, &inst->operands[0], inst->result.value_type, KRT_REG_RAX, KRT_REG_RDX);
            emit_store_value(ctx, &inst->result);
        }
        break;

    case KRT_IR_PHI: {
        if (inst->result.type == KRT_IR_VALUE_TEMP) {
            alloc_temp_slot(ctx, inst->result.data.index);
        }
        break;
    }

    case KRT_IR_SYSCALL: {
        if (inst->operand_count < 1) {
            break;
        }
        KrtIRValue* syscall_num = &inst->operands[0];
        int arg_count = inst->operand_count - 1;
        if (arg_count > g_syscall_arg_reg_count) {
            arg_count = g_syscall_arg_reg_count;
        }

        for (int i = arg_count - 1; i >= 0; i--) {
            KrtIRValue* arg = &inst->operands[i + 1];
            int target_reg = g_syscall_arg_regs[i];
            emit_load_value_to_reg(ctx, arg, target_reg);
        }

        emit_load_value_to_reg(ctx, syscall_num, KRT_REG_RAX);

        emit_byte(ctx, 0x0F);
        emit_byte(ctx, 0x05);

        emit_store_temp_result(ctx, inst, KRT_REG_RAX);
        break;
    }

    default:
        break;
    }
}

static void generate_block(KROCodegenContext* ctx, KrtIRBasicBlock* block) {
    if (!block) {
        return;
    }

    ctx->current_block = block;
    int block_sym_idx = find_block_symbol(ctx, block);
    if (block_sym_idx >= 0) {
        kro_update_symbol_value(ctx->writer, block_sym_idx, kro_get_code_offset(ctx->writer));
    }

    KrtIRInst* inst = block->first_inst;
    while (inst) {
        if (ctx->failed) {
            break;
        }
        if (emit_tail_call(ctx, inst)) {
            break;
        }
        if (can_fuse_integer_branch(ctx, block, inst)) {
            KrtTokenType type = KrtTokenIntegerCommon(inst->operands[0].value_type, inst->operands[1].value_type);
            int compare_unsigned = KrtTokenIsUnsigned(type);
            emit_scalar_compare_flags(ctx, inst, type);
            emit_branch_targets(ctx, integer_condition(inst->opcode, compare_unsigned) - 0x10);
            break;
        }
        generate_instruction(ctx, inst);
        if (inst->result.type == KRT_IR_VALUE_TEMP) {
            KROTempSlot* result = find_temp_location(ctx, inst->result.data.index);
            if (result && result->early_tail_accumulate) {
                emit_tail_accumulate(ctx, true, KRT_REG_RAX);
            }
        }
        if (inst->opcode == KRT_IR_RETURN || inst->opcode == KRT_IR_JUMP || inst->opcode == KRT_IR_BRANCH) {
            break;
        }
        inst = inst->next;
    }
}

static int calculate_function_stack_size(KROCodegenContext* ctx) {
    int stack_size = KRT_KRO_SHADOW_SPACE_SIZE + ctx->current_stack_offset;
    stack_size = (stack_size + 15) & ~15;
    return stack_size;
}

static bool generate_function(KROCodegenContext* ctx, KrtIRFunction* func, KrtIRModule* module) {
    if (!ctx || !func || !func->name) {
        KrtError("KRO generate_function: invalid function");
        return false;
    }
    ctx->failed = false;
    /* Exception support: raw setjmp/longjmp stubs for the static, libc-free
     * target.  Buffer layout matches KRT_JMP_BUF_* in IrGen.c. */
    if (strcmp(func->name, "__krt_setjmp") == 0) {
#ifdef _WIN32
        static const uint8_t krt_setjmp[] = {
            0x48, 0x89, 0x19, 0x48, 0x89, 0x69, 0x08, 0x48, 0x89, 0x71, 0x10, 0x48, 0x89, 0x79, 0x18, 0x4C, 0x89, 0x61,
            0x20, 0x4C, 0x89, 0x69, 0x28, 0x4C, 0x89, 0x71, 0x30, 0x4C, 0x89, 0x79, 0x38, 0x48, 0x8D, 0x44, 0x24, 0x08,
            0x48, 0x89, 0x41, 0x40, 0x48, 0x8B, 0x44, 0x24, 0x00, 0x48, 0x89, 0x41, 0x48, 0x31, 0xC0, 0xC3};
#else
        static const uint8_t krt_setjmp[] = {0x48, 0x89, 0x1F, 0x48, 0x89, 0x6F, 0x08, 0x4C, 0x89, 0x67, 0x10,
                                             0x4C, 0x89, 0x6F, 0x18, 0x4C, 0x89, 0x77, 0x20, 0x4C, 0x89, 0x7F,
                                             0x28, 0x48, 0x8D, 0x44, 0x24, 0x08, 0x48, 0x89, 0x47, 0x60, 0x48,
                                             0x8B, 0x04, 0x24, 0x48, 0x89, 0x47, 0x38, 0x31, 0xC0, 0xC3};
#endif
        emit_bytes(ctx, krt_setjmp, sizeof(krt_setjmp));
        return true;
    }
    if (strcmp(func->name, "__krt_longjmp") == 0) {
#ifdef _WIN32
        static const uint8_t krt_longjmp[] = {0x48, 0x8B, 0x19, 0x48, 0x8B, 0x69, 0x08, 0x48, 0x8B, 0x71, 0x10, 0x48,
                                              0x8B, 0x79, 0x18, 0x4C, 0x8B, 0x61, 0x20, 0x4C, 0x8B, 0x69, 0x28, 0x4C,
                                              0x8B, 0x71, 0x30, 0x4C, 0x8B, 0x79, 0x38, 0x4C, 0x8B, 0x41, 0x48, 0x48,
                                              0x8B, 0x41, 0x40, 0x48, 0x89, 0xC4, 0x48, 0x89, 0xD0, 0x48, 0x85, 0xD2,
                                              0x75, 0x05, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x41, 0xFF, 0xE0};
#else
        static const uint8_t krt_longjmp[] = {
            0x48, 0x8B, 0x1F, 0x48, 0x8B, 0x6F, 0x08, 0x4C, 0x8B, 0x67, 0x10, 0x4C, 0x8B, 0x6F, 0x18, 0x4C, 0x8B,
            0x77, 0x20, 0x4C, 0x8B, 0x7F, 0x28, 0x4C, 0x8B, 0x47, 0x38, 0x48, 0x8B, 0x47, 0x60, 0x48, 0x89, 0xC4,
            0x48, 0x89, 0xF0, 0x48, 0x85, 0xF6, 0x75, 0x05, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x41, 0xFF, 0xE0};
#endif
        emit_bytes(ctx, krt_longjmp, sizeof(krt_longjmp));
        return true;
    }
    if (!prepare_temporary_storage(ctx, func)) {
        KrtError("KRO temporary storage allocation failed");
        return false;
    }
    if (func->param_count > 0 && !func->params) {
        KrtError("KRO function %s declares %d parameters but has no parameter table", func->name, func->param_count);
        return false;
    }

    // SSA 优化在 Kro 后端暂不启用：寄存器分配直接消费原始 IR。若要在流水
    // 线层统一启用，应只执行一次，避免后端改写共享 IR（详见审计条目 24/75）。

    bool has_mangled_main = kro_module_has_mangled_main(module);
    int is_entry_point = is_entry_point_function(func->name, has_mangled_main);
    int is_main = (strcmp(func->name, "main") == 0);

    ctx->is_main_func = is_entry_point;
    ctx->local_var_count = 0;
    ctx->current_stack_offset = 0;
    /* Slots are initialized when allocated; unused capacity needs no clearing. */
    ctx->temp_slot_count = 0;
    ctx->func_index++;
    ctx->current_function_id = ctx->func_index;
    ctx->current_function_name = func->name;
    ctx->current_function = func;
    ctx->tail_site_count = 0;
    ctx->rotated_tail_leaf = NULL;
    ctx->tail_acc_opcode = KRT_IR_NOP;
    ctx->tail_register_argument = false;
    memset(ctx->tail_arg_offsets, 0, sizeof(ctx->tail_arg_offsets));
    ctx->current_block = NULL;
    if (func->param_count > KRT_KRO_MAX_ARGS) {
        KrtError("KRO function %s exceeds the %d parameter limit", func->name, KRT_KRO_MAX_ARGS);
        return false;
    }
    ctx->current_param_count = func->param_count;
    memset(ctx->arg_stack_offsets, 0, sizeof(ctx->arg_stack_offsets));
    memset(ctx->arg_address_taken, 0, sizeof(ctx->arg_address_taken));
    memset(ctx->arg_packed, 0, sizeof(ctx->arg_packed));
    memset(ctx->packed_reg_bits, 0, sizeof(ctx->packed_reg_bits));
    memset(ctx->packed_reg_save_offsets, 0, sizeof(ctx->packed_reg_save_offsets));
    memset(ctx->packed_reg_needs_zero, 0, sizeof(ctx->packed_reg_needs_zero));

    char epilogue_name[64];
    KrtIRBasicBlock epilogue_block = {0};
    epilogue_block.id = -1;
    make_block_symbol_name(ctx, &epilogue_block, epilogue_name, sizeof(epilogue_name));
    ctx->epilogue_symbol = kro_add_symbol(ctx->writer, epilogue_name, KRO_SYM_NOTYPE, KRO_BIND_LOCAL, KRO_SEC_TEXT, 0);
    if (ctx->epilogue_symbol < 0) {
        KrtError("KRO function %s: unable to create epilogue symbol", func->name);
        return false;
    }

    plan_function_storage(ctx, func);
    if (ctx->failed) {
        return false;
    }
    int stack_size = calculate_function_stack_size(ctx);

    KrtIRBasicBlock* fast_leaf = emit_leaf_return_guard(ctx, func);
    emit_function_prologue(ctx, stack_size);

    int reg_index = 0, incoming_stack = 16 + KRT_KRO_SHADOW_SPACE_SIZE;
    for (int i = 0; i < ctx->current_param_count; i++) {
        int words = !func->params[i].is_array && KrtTokenIntegerBits(func->params[i].type) > 64 ? 2 : 1;
        if (reg_index + words <= g_arg_reg_count) {
            int source = g_arg_regs[reg_index++];
            emit_store_parameter_word(ctx, func, i, 0, source);
            if (words == 2) {
                emit_store_parameter_word(ctx, func, i, 1, g_arg_regs[reg_index++]);
            }
        } else {
            emit_load_from_stack(ctx, -incoming_stack, KRT_REG_RAX);
            emit_store_parameter_word(ctx, func, i, 0, KRT_REG_RAX);
            if (words == 2) {
                emit_load_from_stack(ctx, -incoming_stack - 8, KRT_REG_RAX);
                emit_store_parameter_word(ctx, func, i, 1, KRT_REG_RAX);
            }
            incoming_stack += words * 8;
        }
    }

    emit_tail_accumulator_init(ctx);
    KrtIRBasicBlock* symbol_block = func->entry_block;
    while (symbol_block) {
        if (fast_leaf && (symbol_block == func->entry_block || symbol_block == fast_leaf)) {
            symbol_block = symbol_block->next;
            continue;
        }
        char block_symbol[64];
        make_block_symbol_name(ctx, symbol_block, block_symbol, sizeof(block_symbol));
        if (kro_find_symbol(ctx->writer, block_symbol) < 0) {
            if (kro_add_symbol(ctx->writer, block_symbol, KRO_SYM_NOTYPE, KRO_BIND_LOCAL, KRO_SEC_TEXT, 0) < 0) {
                KrtError("KRO function %s: unable to create block symbol", func->name);
                return false;
            }
        }
        symbol_block = symbol_block->next;
    }

    if (fast_leaf) {
        KrtIRBasicBlock* nonleaf = func->entry_block->succs[func->entry_block->succs[0] == fast_leaf ? 1 : 0];
        KrtIRBasicBlock* first = func->entry_block->next;
        if (first == fast_leaf) {
            first = first->next;
        }
        if (first != nonleaf) {
            emit_jump_to_block(ctx, nonleaf);
        }
    }
    KrtIRBasicBlock* last_block = NULL;
    for (KrtIRBasicBlock* block = func->entry_block; block; block = block->next) {
        if (fast_leaf && (block == func->entry_block || block == fast_leaf)) {
            continue;
        }
        generate_block(ctx, block);
        if (ctx->failed) {
            return false;
        }
        last_block = block;
    }
    KrtIRInst* last = last_block ? last_block->first_inst : NULL;
    while (last && last->next && last->opcode != KRT_IR_RETURN && last->opcode != KRT_IR_JUMP &&
           last->opcode != KRT_IR_BRANCH) {
        last = last->next;
    }
    bool falls_through =
        !last || (last->opcode != KRT_IR_RETURN && last->opcode != KRT_IR_JUMP && last->opcode != KRT_IR_BRANCH);
    if (falls_through) {
        bool called_entry = false;
        if (is_main && has_mangled_main && !is_entry_point) {
            emit_call_local(ctx, "_KrtMainEntry");
            called_entry = true;
        }
        if (!called_entry) {
            emit_load_imm64(ctx, 0);
        }
        emit_tail_accumulate(ctx, false, KRT_REG_RAX);
    }
    kro_update_symbol_value(ctx->writer, ctx->epilogue_symbol, kro_get_code_offset(ctx->writer));
    emit_function_epilogue(ctx);
    return !ctx->failed;
}

static bool generate_data_section(KROCodegenContext* ctx, KrtIRModule* module) {
    if (!module || !ctx || !ctx->writer) {
        return false;
    }

    if (module->string_const_count > 0 && module->string_constants) {
        ctx->string_const_sym_indices = (int32_t*)KRT_MALLOC(module->string_const_count * sizeof(int32_t));
        if (!ctx->string_const_sym_indices) {
            return false;
        }
        ctx->string_const_count = module->string_const_count;
        for (int i = 0; i < module->string_const_count; i++) {
            ctx->string_const_sym_indices[i] = -1;
        }

        for (int i = 0; i < module->string_const_count; i++) {
            const char* str = module->string_constants[i];
            if (!str) {
                continue;
            }
            uint32_t rodata_offset = kro_get_rodata_offset(ctx->writer);

            /* The lexer already decoded escapes. Reinterpreting them here
             * corrupts literal backslashes (including embedded source text). */
            size_t len = strlen(str);
            if (len >= UINT32_MAX) {
                KrtError("KRO string constant exceeds object storage limit");
                return false;
            }
            kro_write_rodata(ctx->writer, str, (uint32_t)len + 1);

            char sym_name[64];
            snprintf(sym_name, sizeof(sym_name), "str_const_%d", i);
            int32_t sym_idx =
                kro_add_symbol(ctx->writer, sym_name, KRO_SYM_OBJECT, KRO_BIND_LOCAL, KRO_SEC_RODATA, rodata_offset);
            if (sym_idx < 0) {
                KrtError("KRO string constant %d: unable to create symbol", i);
                return false;
            }
            ctx->string_const_sym_indices[i] = sym_idx;
        }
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
            KrtError("KRO global %s: unable to create symbol", global->name);
            return false;
        }
    }
    return true;
}

bool KrtKrtGenerate(FILE* output_file, const char* output_filename, KrtIRModule* module) {
    (void)output_file;
    if (!module) {
        return false;
    }

    KROCodegenContext ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.optimization_level = module->optimization_level;
    if (!output_filename) {
        output_filename = "output.kro";
    }
    ctx.writer = kro_writer_create(KRO_ARCH_X86_64);

    if (!ctx.writer) {
        return false;
    }

    for (KrtIRFunction* func = module->functions; func; func = func->next) {
        if (!func->name) {
            KrtError("KRO function is missing a name");
            kro_writer_destroy(ctx.writer);
            return false;
        }
    }

    if (!generate_data_section(&ctx, module)) {
        KRT_FREE(ctx.string_const_sym_indices);
        kro_writer_destroy(ctx.writer);
        return false;
    }

    int func_count = 0;
    KrtIRFunction* temp_func = module->functions;
    while (temp_func) {
        func_count++;
        temp_func = temp_func->next;
    }

    if (func_count == 0) {
        /* Globals and string constants still require a valid object without a text section. */
        bool ok = kro_write_file(ctx.writer, output_filename);
        kro_writer_destroy(ctx.writer);
        KRT_FREE(ctx.string_const_sym_indices);
        return ok;
    }

    int* sym_indices = (int*)KRT_MALLOC(func_count * sizeof(int));
    if (!sym_indices) {
        kro_writer_destroy(ctx.writer);
        if (ctx.string_const_sym_indices) {
            KRT_FREE(ctx.string_const_sym_indices);
        }
        return false;
    }

    int func_idx = 0;

    bool has_mangled_main = kro_module_has_mangled_main(module);

    KrtIRFunction* func = module->functions;
    while (func) {
        uint32_t func_offset = kro_get_code_offset(ctx.writer);
        int sym_idx = kro_add_symbol(ctx.writer, func->name, KRO_SYM_FUNC, KRO_BIND_GLOBAL, KRO_SEC_TEXT, func_offset);
        if (sym_idx < 0) {
            KrtError("KRO function %s: unable to create symbol", func->name);
            KRT_FREE(sym_indices);
            KRT_FREE(ctx.string_const_sym_indices);
            kro_writer_destroy(ctx.writer);
            return false;
        }
        sym_indices[func_idx] = sym_idx;

        if (is_entry_point_function(func->name, has_mangled_main)) {
            kro_set_entry_point(ctx.writer, func_offset);
        }

        func = func->next;
        func_idx++;
    }

    kro_set_code_offset(ctx.writer, 0);

    func_idx = 0;
    func = module->functions;
    while (func) {
        while (kro_get_code_offset(ctx.writer) & 15) {
            emit_byte(&ctx, 0x90);
        }
        uint32_t actual_offset = kro_get_code_offset(ctx.writer);

        if (sym_indices[func_idx] >= 0) {
            kro_update_symbol_value(ctx.writer, sym_indices[func_idx], actual_offset);
        }

        if (is_entry_point_function(func->name, has_mangled_main)) {
            kro_set_entry_point(ctx.writer, actual_offset);
        }

        if (!generate_function(&ctx, func, module)) {
            release_temporary_storage(&ctx);
            KRT_FREE(sym_indices);
            KRT_FREE(ctx.string_const_sym_indices);
            kro_writer_destroy(ctx.writer);
            return false;
        }
        func = func->next;
        func_idx++;
    }

    KRT_FREE(sym_indices);
    release_temporary_storage(&ctx);

    {
        const char* main_name = "_KrtMainEntry";
        int main_sym = kro_find_symbol(ctx.writer, main_name);
        if (main_sym < 0) {
            main_name = "main";
            main_sym = kro_find_symbol(ctx.writer, main_name);
        }
        if (main_sym < 0) {
            main_name = "_ZN4MainEv";
            main_sym = kro_find_symbol(ctx.writer, main_name);
        }

        if (main_sym >= 0) {
            uint32_t start_offset = kro_get_code_offset(ctx.writer);
            if (kro_add_symbol(ctx.writer, "_start", KRO_SYM_FUNC, KRO_BIND_GLOBAL, KRO_SEC_TEXT, start_offset) < 0) {
                KrtError("KRO entry: unable to create _start symbol");
                ctx.failed = true;
            } else {
                kro_set_entry_point(ctx.writer, start_offset);

#ifdef _WIN32
                emit_bytes(&ctx, (const uint8_t*)"\x48\x83\xEC\x28", 4);
#endif
                uint8_t call_op = 0xE8;
                emit_byte(&ctx, call_op);
                uint32_t reloc_offset = kro_get_code_offset(ctx.writer);
                emit_u32(&ctx, 0);
                kro_add_reloc(ctx.writer, KRO_SEC_TEXT, reloc_offset, main_sym, KRO_RELOC_PC32, 0);

#ifdef _WIN32
                emit_move_reg_to_reg(&ctx, KRT_REG_RAX, KRT_REG_RCX);
                emit_call_external(&ctx, "ExitProcess");
#else
                /* Only the process entry point exits; main returns like any function. */
                emit_bytes(&ctx, (const uint8_t*)"\x48\x89\xc7", 3);

                /* mov rax, 60 (sys_exit) */
                emit_bytes(&ctx, (const uint8_t*)"\x48\xc7\xc0\x3c\x00\x00\x00", 7);

                /* syscall */
                emit_bytes(&ctx, (const uint8_t*)"\x0f\x05", 2);
#endif
            }
        }
    }

    bool ok = !ctx.failed && kro_write_file(ctx.writer, output_filename);
    KRT_FREE(ctx.string_const_sym_indices);
    kro_writer_destroy(ctx.writer);
    return ok;
}
