#include "X86RegAlloc.h"
#include "../../BackendAllocation.h"
#include "../../../Middle/Ir/IrSsa.h"
#include <limits.h>
#include <stdint.h>
#include <string.h>

static const char* g_register_names[] = {"rax", "rbx", "rcx", "rdx", "rsi", "rdi", "r8",
                                         "r9",  "r10", "r11", "r12", "r13", "r14", "r15"};
static const char* g_register_names_32[] = {"eax", "ebx",  "ecx",  "edx",  "esi",  "edi",  "r8d",
                                            "r9d", "r10d", "r11d", "r12d", "r13d", "r14d", "r15d"};
static const char* g_register_names_16[] = {"ax",  "bx",   "cx",   "dx",   "si",   "di",   "r8w",
                                            "r9w", "r10w", "r11w", "r12w", "r13w", "r14w", "r15w"};
static const char* g_register_names_8[] = {"al",  "bl",   "cl",   "dl",   "sil",  "dil",  "r8b",
                                           "r9b", "r10b", "r11b", "r12b", "r13b", "r14b", "r15b"};

static int g_register_count = X86_REGISTER_COUNT;

#ifndef _WIN32
static const char* g_arg_regs[] = {"rdi", "rsi", "rdx", "rcx", "r8", "r9"};
static const int g_arg_reg_count = 6;
static const int g_xmm_arg_count = 8;
#else
static const char* g_arg_regs[] = {"rcx", "rdx", "r8", "r9"};
static const int g_arg_reg_count = 4;
static const int g_xmm_arg_count = 4;
#endif

static const char* g_callee_saved_regs[] = {"rbx", "r12", "r13", "r14", "r15"};
#define KRT_X86_NUM_CALLEE_SAVED_REGS 5

typedef struct {
    FILE* output;
    CodegenContext* ctx;
    KrtIRBasicBlock* current_block;
    int label_counter;
} Emitter;

static void emit_load_value(Emitter* em, KrtIRValue* value, const char* target_reg);
static void emit_store_result(Emitter* em, KrtIRValue* result, const char* source_reg);
static void emit_load_as(Emitter* em, KrtIRValue* value, const char* target_reg, KrtTokenType type);
static void emit_truth_value(Emitter* em, KrtIRValue* value);
static void emit_load_float_xmm(Emitter* em, KrtIRValue* value, int xmm_index, int as_double);
static void emit_call(Emitter* em, const char* func_name, KrtIRValue* callee, KrtIRValue* args, int arg_count,
                      KrtIRValue* result);
static void emit_instruction(Emitter* em, KrtIRInst* inst);
static void emit_basic_block(Emitter* em, KrtIRBasicBlock* block);
static void emit_function_prologue(FILE* output, CodegenContext* ctx);
static void emit_function_epilogue(FILE* output, CodegenContext* ctx);

static int type_is_float(KrtTokenType type) {
    return type == TOKEN_FLOAT32 || type == TOKEN_FLOAT64;
}

static int type_bits(KrtTokenType type) {
    int bits = KrtTokenIntegerBits(type);
    if (bits > 0) {
        return bits;
    }
    if (type == TOKEN_BOOL || type == TOKEN_CHAR) {
        return 8;
    }
    return 0;
}

static int type_unsigned(KrtTokenType type) {
    if (KrtTokenIsUnsigned(type)) {
        return 1;
    }
    return type == TOKEN_BOOL || type == TOKEN_CHAR;
}

static int value_is_float(const KrtIRValue* value) {
    return value && type_is_float(value->value_type);
}

static int value_is_float64(const KrtIRValue* value) {
    return value && value->value_type == TOKEN_FLOAT64;
}

static int register_index(const char* reg) {
    if (!reg) {
        return -1;
    }
    for (int i = 0; i < g_register_count; i++) {
        if (strcmp(g_register_names[i], reg) == 0) {
            return i;
        }
    }
    return -1;
}

static void emit_normalize_reg(FILE* output, KrtTokenType type, const char* reg) {
    int bits = type_bits(type);
    if (!output || !reg || bits <= 0 || bits >= 64) {
        return;
    }
    int idx = register_index(reg);
    if (idx < 0) {
        return;
    }
    const char* r64 = g_register_names[idx];
    const char* r32 = g_register_names_32[idx];
    const char* r16 = g_register_names_16[idx];
    const char* r8 = g_register_names_8[idx];
    int is_unsigned = type_unsigned(type);
    if (bits == 8) {
        if (is_unsigned) {
            fprintf(output, "    movzx %s, %s\n", r32, r8);
        } else {
            fprintf(output, "    movsx %s, %s\n", r64, r8);
        }
    } else if (bits == 16) {
        if (is_unsigned) {
            fprintf(output, "    movzx %s, %s\n", r32, r16);
        } else {
            fprintf(output, "    movsx %s, %s\n", r64, r16);
        }
    } else if (bits == 32) {
        if (is_unsigned) {
            fprintf(output, "    mov %s, %s\n", r32, r32);
        } else {
            fprintf(output, "    movsxd %s, %s\n", r64, r32);
        }
    }
}

static void sanitize_label_name(const char* name, char* out, size_t out_size) {
    if (!name || !out || out_size == 0) {
        return;
    }
    size_t j = 0;
    for (size_t i = 0; name[i] && j < out_size - 1; i++) {
        char c = name[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '$' ||
            c == '.') {
            out[j++] = c;
        } else {
            out[j++] = '_';
        }
    }
    out[j] = '\0';
}

static void format_block_label(Emitter* em, KrtIRBasicBlock* block, char* out, size_t out_size) {
    char safe_func[X86_MAX_LABEL_LEN];
    char safe_block[X86_MAX_LABEL_LEN];
    sanitize_label_name(em && em->ctx && em->ctx->current_func ? em->ctx->current_func->name : "func", safe_func,
                        sizeof(safe_func));
    sanitize_label_name(block && block->label ? block->label : "block", safe_block, sizeof(safe_block));
    snprintf(out, out_size, "%s_%s", safe_func, safe_block);
}

static void temp_array_init(TempLocationArray* arr, int initial_capacity) {
    arr->locations = (TempLocation*)backend_allocate_zeroed(initial_capacity, sizeof(TempLocation));
    arr->usage = (int*)backend_allocate_zeroed(initial_capacity, sizeof(int));
    arr->count = 0;
    arr->capacity = initial_capacity;
}

static bool temp_array_ensure_capacity(TempLocationArray* arr, int needed) {
    if (!arr || needed <= 0) {
        return true;
    }
    if (needed <= arr->capacity) {
        return true;
    }
    if (needed == INT_MAX) {
        KrtError("X86 temp array capacity overflow");
        return false;
    }
    int new_capacity = arr->capacity > 0 ? arr->capacity : X86_TEMP_INITIAL_CAPACITY;
    while (new_capacity <= needed) {
        if (new_capacity > (INT_MAX / X86_TEMP_GROWTH_FACTOR)) {
            new_capacity = needed + 1;
            break;
        }
        new_capacity *= X86_TEMP_GROWTH_FACTOR;
    }
    TempLocation* new_locs = (TempLocation*)backend_reallocate(arr->locations, new_capacity * sizeof(TempLocation));
    int* new_usage = (int*)backend_reallocate(arr->usage, new_capacity * sizeof(int));
    if (new_locs) {
        memset(new_locs + arr->capacity, 0, (new_capacity - arr->capacity) * sizeof(TempLocation));
    }
    if (new_usage) {
        memset(new_usage + arr->capacity, 0, (new_capacity - arr->capacity) * sizeof(int));
    }
    arr->locations = new_locs;
    arr->usage = new_usage;
    arr->capacity = new_capacity;
    return true;
}

static void temp_array_destroy(TempLocationArray* arr) {
    KRT_FREE(arr->locations);
    KRT_FREE(arr->usage);
    arr->locations = NULL;
    arr->usage = NULL;
    arr->count = 0;
    arr->capacity = 0;
}

static int var_table_index(CodegenContext* ctx, const char* name) {
    if (!ctx || !name || !ctx->var_offsets) {
        return -1;
    }
    for (int i = 0; i < ctx->var_count; i++) {
        if (ctx->var_offsets[i].name && strcmp(ctx->var_offsets[i].name, name) == 0) {
            return i;
        }
    }
    return -1;
}

static int register_var_slot(CodegenContext* ctx, const char* name) {
    if (!ctx || !name) {
        return -1;
    }
    int idx = var_table_index(ctx, name);
    if (idx >= 0) {
        return ctx->var_offsets[idx].offset;
    }
    if (ctx->var_count >= ctx->var_capacity) {
        int new_capacity = ctx->var_capacity > 0 ? ctx->var_capacity * 2 : 32;
        if (new_capacity <= ctx->var_capacity || new_capacity > INT_MAX / (int)sizeof(*ctx->var_offsets)) {
            KrtError("X86 variable offset table capacity overflow");
            ctx->failed = 1;
            return -1;
        }
        void* grown = KRT_REALLOC(ctx->var_offsets, (size_t)new_capacity * sizeof(*ctx->var_offsets));
        if (!grown) {
            KrtError("X86 variable offset table allocation failed (%d entries)", new_capacity);
            ctx->failed = 1;
            return -1;
        }
        ctx->var_offsets = grown;
        ctx->var_capacity = new_capacity;
    }
    char* name_copy = KRT_STRDUP(name);
    if (!name_copy) {
        KrtError("X86 variable name allocation failed for '%s'", name);
        ctx->failed = 1;
        return -1;
    }
    ctx->next_var_offset += 8;
    ctx->var_offsets[ctx->var_count].name = name_copy;
    ctx->var_offsets[ctx->var_count].offset = ctx->next_var_offset;
    return ctx->var_offsets[ctx->var_count++].offset;
}

static int find_max_temp_index(KrtIRFunction* func) {
    int max_temp = -1;
    if (!func) {
        return max_temp;
    }
    KrtIRBasicBlock* block = func->entry_block;
    while (block) {
        KrtIRInst* inst = block->first_inst;
        while (inst) {
            for (int i = 0; i < inst->operand_count; i++) {
                if (inst->operands[i].type == KRT_IR_VALUE_TEMP && inst->operands[i].data.index > max_temp) {
                    max_temp = inst->operands[i].data.index;
                }
            }
            if (inst->result.type == KRT_IR_VALUE_TEMP && inst->result.data.index > max_temp) {
                max_temp = inst->result.data.index;
            }
            inst = inst->next;
        }
        block = block->next;
    }
    return max_temp;
}

static int register_used_callee_saved_regs(CodegenContext* ctx, int max_temp) {
    int used[KRT_X86_NUM_CALLEE_SAVED_REGS] = {0};
    if (ctx->regalloc) {
        RegAllocResult* alloc = (RegAllocResult*)ctx->regalloc;
        for (int t = 0; t <= max_temp; t++) {
            const char* reg = regalloc_get_reg_name(alloc, t);
            if (!reg) {
                continue;
            }
            for (int j = 0; j < KRT_X86_NUM_CALLEE_SAVED_REGS; j++) {
                if (strcmp(reg, g_callee_saved_regs[j]) == 0) {
                    used[j] = 1;
                    break;
                }
            }
        }
    }
    int offset = 0;
    ctx->callee_saved_count = 0;
    for (int j = 0; j < KRT_X86_NUM_CALLEE_SAVED_REGS; j++) {
        if (!used[j]) {
            continue;
        }
        offset += 8;
        ctx->callee_saved_used[ctx->callee_saved_count] = g_callee_saved_regs[j];
        ctx->callee_saved_offsets[ctx->callee_saved_count] = offset;
        ctx->callee_saved_count++;
    }
    return offset;
}

static void register_params_and_locals(CodegenContext* ctx, KrtIRFunction* func) {
    if (func->params) {
        for (int i = 0; i < func->param_count; i++) {
            if (func->params[i].name) {
                register_var_slot(ctx, func->params[i].name);
            }
        }
    }
    KrtIRBasicBlock* block = func->entry_block;
    while (block) {
        KrtIRInst* inst = block->first_inst;
        while (inst) {
            for (int i = 0; i < inst->operand_count; i++) {
                KrtIRValue* value = &inst->operands[i];
                if (value->type == KRT_IR_VALUE_VAR && value->data.name &&
                    !KrtIrModuleFindGlobal(ctx->current_module, value->data.name)) {
                    register_var_slot(ctx, value->data.name);
                }
            }
            if (inst->result.type == KRT_IR_VALUE_VAR && inst->result.data.name &&
                !KrtIrModuleFindGlobal(ctx->current_module, inst->result.data.name)) {
                register_var_slot(ctx, inst->result.data.name);
            }
            inst = inst->next;
        }
        block = block->next;
    }
}

static int calculate_stack_size(int frame_bytes) {
    if (frame_bytes <= 0) {
        return X86_MIN_STACK_SIZE;
    }
    int aligned = (frame_bytes + (X86_STACK_ALIGNMENT - 1)) & ~(X86_STACK_ALIGNMENT - 1);
    if (aligned < X86_MIN_STACK_SIZE) {
        aligned = X86_MIN_STACK_SIZE;
    }
    return aligned;
}

static void plan_frame_layout(CodegenContext* ctx, KrtIRFunction* func) {
    int max_temp = find_max_temp_index(func);
    if (max_temp >= 0) {
        if (max_temp == INT_MAX) {
            KrtError("X86 temp index exceeds supported range");
            ctx->failed = 1;
            return;
        }
        if (!temp_array_ensure_capacity(&ctx->temp_locations, max_temp + 1)) {
            ctx->failed = 1;
            return;
        }
    }
    int callee_bytes = register_used_callee_saved_regs(ctx, max_temp);
    ctx->next_var_offset = callee_bytes;
    register_params_and_locals(ctx, func);

    int spill_base = ctx->next_var_offset;
    int spill_space = 0;
    if (ctx->regalloc) {
        spill_space = ((RegAllocResult*)ctx->regalloc)->stack_space_needed;
    }
    int temp_base = spill_base + spill_space;
    int temp_region = max_temp >= 0 ? (max_temp + 1) * 8 : 0;
    ctx->temp_stack_base = temp_base;
    int frame_bytes = temp_base + temp_region;

    for (int t = 0; t <= max_temp; t++) {
        const char* reg = ctx->regalloc ? regalloc_get_reg_name((RegAllocResult*)ctx->regalloc, t) : NULL;
        if (reg) {
            codegen_set_temp_in_register(ctx, t, reg);
            continue;
        }
        int spill_offset = ctx->regalloc ? regalloc_get_stack_offset((RegAllocResult*)ctx->regalloc, t) : -1;
        if (spill_offset > 0) {
            codegen_set_temp_on_stack(ctx, t, spill_base + spill_offset);
        } else {
            codegen_set_temp_on_stack(ctx, t, temp_base + (t + 1) * 8);
        }
    }

    ctx->stack_size = calculate_stack_size(frame_bytes);
}

void codegen_context_init(CodegenContext* ctx, KrtIRFunction* func, KrtIRModule* module) {
    if (!ctx || !func) {
        return;
    }

    memset(ctx, 0, sizeof(CodegenContext));
    ctx->current_func = func;
    ctx->current_module = module;

    temp_array_init(&ctx->temp_locations, X86_TEMP_INITIAL_CAPACITY);

    ctx->regalloc = x86_allocate_registers(func);
    if (!ctx->regalloc) {
        ctx->failed = 1;
    }
    plan_frame_layout(ctx, func);
}

void codegen_context_destroy(CodegenContext* ctx) {
    if (!ctx) {
        return;
    }
    temp_array_destroy(&ctx->temp_locations);
    for (int i = 0; i < ctx->var_count; i++) {
        KRT_FREE(ctx->var_offsets[i].name);
    }
    KRT_FREE(ctx->var_offsets);
    ctx->var_offsets = NULL;
    ctx->var_count = 0;
    ctx->var_capacity = 0;
    if (ctx->regalloc) {
        x86_regalloc_destroy((RegAllocResult*)ctx->regalloc);
        ctx->regalloc = NULL;
    }
}

TempLocation* codegen_get_temp_location(CodegenContext* ctx, int temp_idx) {
    if (!ctx || temp_idx < 0 || temp_idx >= ctx->temp_locations.capacity) {
        return NULL;
    }
    return &ctx->temp_locations.locations[temp_idx];
}

void codegen_set_temp_in_register(CodegenContext* ctx, int temp_idx, const char* reg) {
    if (!ctx || temp_idx < 0 || temp_idx >= ctx->temp_locations.capacity) {
        return;
    }
    if (!reg) {
        ctx->temp_locations.locations[temp_idx].type = TEMP_LOC_NONE;
        ctx->temp_locations.locations[temp_idx].reg = NULL;
        return;
    }
    ctx->temp_locations.locations[temp_idx].type = TEMP_LOC_REGISTER;
    ctx->temp_locations.locations[temp_idx].reg = reg;
}

void codegen_set_temp_on_stack(CodegenContext* ctx, int temp_idx, int offset) {
    if (!ctx || temp_idx < 0 || temp_idx >= ctx->temp_locations.capacity) {
        return;
    }
    ctx->temp_locations.locations[temp_idx].type = TEMP_LOC_STACK;
    ctx->temp_locations.locations[temp_idx].offset = offset;
}

int codegen_get_var_offset(CodegenContext* ctx, const char* var_name) {
    int idx = var_table_index(ctx, var_name);
    if (idx >= 0) {
        return ctx->var_offsets[idx].offset;
    }
    KrtError("X86 backend: no frame slot for variable '%s'", var_name ? var_name : "<null>");
    ctx->failed = 1;
    return -1;
}

static void emit_load_local_slot(FILE* output, CodegenContext* ctx, const char* var_name, const char* target_reg) {
    int offset = codegen_get_var_offset(ctx, var_name);
    if (offset >= 0) {
        fprintf(output, "    mov %s, [rbp - %d]\n", target_reg, offset);
    }
}

static void emit_store_local_slot(FILE* output, CodegenContext* ctx, const char* var_name, const char* source_reg) {
    int offset = codegen_get_var_offset(ctx, var_name);
    if (offset >= 0) {
        fprintf(output, "    mov [rbp - %d], %s\n", offset, source_reg);
    }
}

void codegen_emit_load_temp(FILE* output, CodegenContext* ctx, int temp_idx, const char* target_reg) {
    if (!output || !ctx || !target_reg) {
        return;
    }
    TempLocation* loc = codegen_get_temp_location(ctx, temp_idx);
    if (!loc) {
        KrtError("X86 backend: invalid temporary index %d", temp_idx);
        ctx->failed = 1;
        return;
    }
    switch (loc->type) {
    case TEMP_LOC_REGISTER:
        if (!loc->reg) {
            KrtError("X86 backend: temporary %d has no register name", temp_idx);
            ctx->failed = 1;
            break;
        }
        if (strcmp(loc->reg, target_reg) != 0) {
            fprintf(output, "    mov %s, %s\n", target_reg, loc->reg);
        }
        break;
    case TEMP_LOC_STACK:
        fprintf(output, "    mov %s, [rbp - %d]\n", target_reg, loc->offset);
        break;
    case TEMP_LOC_NONE:
    default:
        codegen_set_temp_on_stack(ctx, temp_idx, ctx->temp_stack_base + (temp_idx + 1) * 8);
        fprintf(output, "    mov %s, [rbp - %d]\n", target_reg, ctx->temp_stack_base + (temp_idx + 1) * 8);
        break;
    }
}

void codegen_emit_store_temp(FILE* output, CodegenContext* ctx, int temp_idx, const char* source_reg) {
    if (!output || !ctx || !source_reg) {
        return;
    }
    TempLocation* loc = codegen_get_temp_location(ctx, temp_idx);
    if (!loc) {
        KrtError("X86 backend: invalid temporary index %d", temp_idx);
        ctx->failed = 1;
        return;
    }
    switch (loc->type) {
    case TEMP_LOC_REGISTER:
        if (!loc->reg) {
            KrtError("X86 backend: temporary %d has no register name", temp_idx);
            ctx->failed = 1;
            break;
        }
        if (strcmp(loc->reg, source_reg) != 0) {
            fprintf(output, "    mov %s, %s\n", loc->reg, source_reg);
        }
        break;
    case TEMP_LOC_STACK:
        fprintf(output, "    mov [rbp - %d], %s\n", loc->offset, source_reg);
        break;
    case TEMP_LOC_NONE:
    default:
        codegen_set_temp_on_stack(ctx, temp_idx, ctx->temp_stack_base + (temp_idx + 1) * 8);
        fprintf(output, "    mov [rbp - %d], %s\n", ctx->temp_stack_base + (temp_idx + 1) * 8, source_reg);
        break;
    }
}

static int var_is_global(CodegenContext* ctx, const char* var_name) {
    return ctx && var_name && KrtIrModuleFindGlobal(ctx->current_module, var_name) != NULL;
}

void codegen_emit_load_var(FILE* output, CodegenContext* ctx, const char* var_name, const char* target_reg) {
    if (!output || !ctx || !var_name || !target_reg) {
        return;
    }
    if (var_is_global(ctx, var_name)) {
        fprintf(output, "    mov %s, [rel %s]\n", target_reg, var_name);
        return;
    }
    emit_load_local_slot(output, ctx, var_name, target_reg);
}

void codegen_emit_store_var(FILE* output, CodegenContext* ctx, const char* var_name, const char* source_reg) {
    if (!output || !ctx || !var_name || !source_reg) {
        return;
    }
    if (var_is_global(ctx, var_name)) {
        fprintf(output, "    mov [rel %s], %s\n", var_name, source_reg);
        return;
    }
    emit_store_local_slot(output, ctx, var_name, source_reg);
}

static void emit_load_value(Emitter* em, KrtIRValue* value, const char* target_reg) {
    if (!em || !value || !target_reg) {
        return;
    }
    FILE* out = em->output;
    switch (value->type) {
    case KRT_IR_VALUE_VOID:
        fprintf(out, "    xor %s, %s\n", target_reg, target_reg);
        break;
    case KRT_IR_VALUE_INTEGER: {
        if (KrtTokenIntegerBits(value->value_type) > 64) {
            KrtError("X86 backend: integer constant exceeds 64 bits");
            em->ctx->failed = 1;
            fprintf(out, "    xor %s, %s\n", target_reg, target_reg);
            break;
        }
        unsigned long long imm = (unsigned long long)value->data.integer;
        if (imm == 0) {
            fprintf(out, "    xor %s, %s\n", target_reg, target_reg);
        } else {
            fprintf(out, "    mov %s, 0x%llx\n", target_reg, imm);
        }
        break;
    }
    case KRT_IR_VALUE_IMM: {
        unsigned long long imm = (unsigned long long)(long long)value->data.imm;
        if (imm == 0) {
            fprintf(out, "    xor %s, %s\n", target_reg, target_reg);
        } else {
            fprintf(out, "    mov %s, 0x%llx\n", target_reg, imm);
        }
        break;
    }
    case KRT_IR_VALUE_IMM_F: {
        unsigned long long bits = 0;
        if (value->value_type == TOKEN_FLOAT32) {
            float narrowed = (float)value->data.imm;
            memcpy(&bits, &narrowed, sizeof(narrowed));
        } else {
            memcpy(&bits, &value->data.imm, sizeof(double));
        }
        if (bits == 0) {
            fprintf(out, "    xor %s, %s\n", target_reg, target_reg);
        } else {
            fprintf(out, "    mov %s, 0x%llx\n", target_reg, bits);
        }
        break;
    }
    case KRT_IR_VALUE_FUNCTION:
        if (value->data.function_name && value->data.function_name[0]) {
            fprintf(out, "    lea %s, [rel %s]\n", target_reg, value->data.function_name);
        } else {
            KrtError("X86 backend: function value has no symbol name");
            em->ctx->failed = 1;
            fprintf(out, "    xor %s, %s\n", target_reg, target_reg);
        }
        break;
    case KRT_IR_VALUE_VAR:
        if (value->data.name) {
            codegen_emit_load_var(out, em->ctx, value->data.name, target_reg);
        } else {
            KrtError("X86 backend: variable value has no name");
            em->ctx->failed = 1;
        }
        break;
    case KRT_IR_VALUE_TEMP:
        codegen_emit_load_temp(out, em->ctx, value->data.index, target_reg);
        break;
    case KRT_IR_VALUE_ARG: {
        int arg_idx = value->data.index;
        KrtIRFunction* func = em->ctx->current_func;
        if (func && arg_idx >= 0 && arg_idx < func->param_count && func->params && func->params[arg_idx].name) {
            emit_load_local_slot(out, em->ctx, func->params[arg_idx].name, target_reg);
        } else {
            KrtError("X86 backend: invalid argument index %d", arg_idx);
            em->ctx->failed = 1;
        }
        break;
    }
    case KRT_IR_VALUE_STRING_CONST: {
        int str_id = value->data.string_const_id;
        int const_count = em->ctx->current_module ? em->ctx->current_module->string_const_count : 0;
        if (str_id < 0 || str_id >= const_count) {
            KrtError("X86 backend: invalid string constant id %d", str_id);
            em->ctx->failed = 1;
            break;
        }
        fprintf(out, "    lea %s, [rel string_const_%d]\n", target_reg, str_id);
        break;
    }
    default:
        KrtError("X86 backend: cannot load IR value type %d", (int)value->type);
        em->ctx->failed = 1;
        fprintf(out, "    xor %s, %s\n", target_reg, target_reg);
        break;
    }
    emit_normalize_reg(out, value->value_type, target_reg);
}

static void emit_store_result(Emitter* em, KrtIRValue* result, const char* source_reg) {
    if (!em || !result || !source_reg) {
        return;
    }
    emit_normalize_reg(em->output, result->value_type, source_reg);
    switch (result->type) {
    case KRT_IR_VALUE_VOID:
        break;
    case KRT_IR_VALUE_VAR:
        if (result->data.name) {
            codegen_emit_store_var(em->output, em->ctx, result->data.name, source_reg);
        } else {
            KrtError("X86 backend: variable result has no name");
            em->ctx->failed = 1;
        }
        break;
    case KRT_IR_VALUE_TEMP:
        codegen_emit_store_temp(em->output, em->ctx, result->data.index, source_reg);
        break;
    case KRT_IR_VALUE_ARG: {
        int arg_idx = result->data.index;
        KrtIRFunction* func = em->ctx->current_func;
        if (func && arg_idx >= 0 && arg_idx < func->param_count && func->params && func->params[arg_idx].name) {
            emit_store_local_slot(em->output, em->ctx, func->params[arg_idx].name, source_reg);
        } else {
            KrtError("X86 backend: invalid argument result index %d", arg_idx);
            em->ctx->failed = 1;
        }
        break;
    }
    default:
        KrtError("X86 backend: cannot store IR result type %d", (int)result->type);
        em->ctx->failed = 1;
        break;
    }
}

static void emit_load_as(Emitter* em, KrtIRValue* value, const char* target_reg, KrtTokenType type) {
    emit_load_value(em, value, target_reg);
    if (type_bits(type) > 0) {
        emit_normalize_reg(em->output, type, target_reg);
    }
}

static void emit_truth_value(Emitter* em, KrtIRValue* value) {
    if (!em || !value) {
        return;
    }
    emit_load_value(em, value, "rax");
    if (value->value_type == TOKEN_FLOAT64) {
        fprintf(em->output, "    shl rax, 1\n");
    } else if (value->value_type == TOKEN_FLOAT32) {
        fprintf(em->output, "    shl eax, 1\n");
    }
    fprintf(em->output, "    test rax, rax\n");
}

static void emit_load_float_xmm(Emitter* em, KrtIRValue* value, int xmm_index, int as_double) {
    if (!em || !value) {
        return;
    }
    emit_load_value(em, value, "rax");
    if (as_double) {
        if (value->value_type == TOKEN_FLOAT32) {
            fprintf(em->output, "    movd xmm%d, eax\n", xmm_index);
            fprintf(em->output, "    cvtss2sd xmm%d, xmm%d\n", xmm_index, xmm_index);
        } else {
            fprintf(em->output, "    movq xmm%d, rax\n", xmm_index);
        }
    } else if (value->value_type == TOKEN_FLOAT64) {
        fprintf(em->output, "    movq xmm%d, rax\n", xmm_index);
        fprintf(em->output, "    cvtsd2ss xmm%d, xmm%d\n", xmm_index, xmm_index);
    } else {
        fprintf(em->output, "    movd xmm%d, eax\n", xmm_index);
    }
}

static void emit_store_float_result(Emitter* em, KrtIRValue* result, int xmm_index) {
    if (!em || !result) {
        return;
    }
    if (result->value_type == TOKEN_FLOAT32) {
        fprintf(em->output, "    movd eax, xmm%d\n", xmm_index);
    } else {
        fprintf(em->output, "    movq rax, xmm%d\n", xmm_index);
    }
    emit_store_result(em, result, "rax");
}

static void emit_binary_op(Emitter* em, KrtIROpcode op, KrtIRValue* lhs, KrtIRValue* rhs, KrtIRValue* result) {
    if (!em || !lhs || !rhs || !result) {
        return;
    }
    KrtTokenType common = KrtTokenIntegerCommon(lhs->value_type, rhs->value_type);
    if (type_bits(common) == 0) {
        common = result->value_type;
    }
    if (type_bits(common) == 0) {
        common = TOKEN_INT64;
    }
    KrtTokenType type = result->value_type;
    if (type_bits(type) == 0) {
        type = common;
    }
    emit_load_as(em, lhs, "rax", type);
    emit_load_as(em, rhs, "r8", type);

    char safe_name[256];
    sanitize_label_name(em->ctx->current_func->name, safe_name, sizeof(safe_name));

    switch (op) {
    case KRT_IR_ADD:
        fprintf(em->output, "    add rax, r8\n");
        break;
    case KRT_IR_SUB:
        fprintf(em->output, "    sub rax, r8\n");
        break;
    case KRT_IR_MUL:
        fprintf(em->output, "    imul rax, r8\n");
        break;
    case KRT_IR_DIV:
    case KRT_IR_MOD: {
        int label_id = em->label_counter++;
        int is_unsigned = type_unsigned(common);
        fprintf(em->output, "    test r8, r8\n");
        fprintf(em->output, "    jnz %s_div_nonzero_%d\n", safe_name, label_id);
        if (op != KRT_IR_MOD) {
            fprintf(em->output, "    xor eax, eax\n");
        }
        fprintf(em->output, "    jmp %s_div_done_%d\n", safe_name, label_id);
        fprintf(em->output, "%s_div_nonzero_%d:\n", safe_name, label_id);
        if (is_unsigned) {
            fprintf(em->output, "    xor rdx, rdx\n");
            fprintf(em->output, "    div r8\n");
            if (op == KRT_IR_MOD) {
                fprintf(em->output, "    mov rax, rdx\n");
            }
        } else {
            fprintf(em->output, "    cmp r8, -1\n");
            fprintf(em->output, "    jne %s_div_general_%d\n", safe_name, label_id);
            if (op == KRT_IR_MOD) {
                fprintf(em->output, "    xor eax, eax\n");
            } else {
                fprintf(em->output, "    neg rax\n");
            }
            fprintf(em->output, "    jmp %s_div_done_%d\n", safe_name, label_id);
            fprintf(em->output, "%s_div_general_%d:\n", safe_name, label_id);
            fprintf(em->output, "    cqo\n");
            fprintf(em->output, "    idiv r8\n");
            if (op == KRT_IR_MOD) {
                fprintf(em->output, "    mov rax, rdx\n");
            }
        }
        fprintf(em->output, "%s_div_done_%d:\n", safe_name, label_id);
        break;
    }
    case KRT_IR_AND:
        fprintf(em->output, "    and rax, r8\n");
        break;
    case KRT_IR_OR:
        fprintf(em->output, "    or rax, r8\n");
        break;
    case KRT_IR_XOR:
        fprintf(em->output, "    xor rax, r8\n");
        break;
    default:
        break;
    }
    emit_store_result(em, result, "rax");
}

static void emit_shift(Emitter* em, KrtIROpcode op, KrtIRValue* lhs, KrtIRValue* rhs, KrtIRValue* result) {
    if (!em || !lhs || !rhs || !result) {
        return;
    }
    KrtTokenType type = result->value_type;
    if (type_bits(type) == 0) {
        type = lhs->value_type;
    }
    if (type_bits(type) == 0) {
        type = TOKEN_INT64;
    }
    int bits = type_bits(type);
    if (bits > 64) {
        bits = 64;
    }
    int is_unsigned = type_unsigned(type);
    int is_left = op == KRT_IR_LSHIFT;
    emit_load_as(em, lhs, "rax", type);
    emit_load_value(em, rhs, "rcx");

    char safe_name[256];
    sanitize_label_name(em->ctx->current_func->name, safe_name, sizeof(safe_name));
    int label_id = em->label_counter++;
    fprintf(em->output, "    cmp rcx, %d\n", bits);
    fprintf(em->output, "    jb %s_shift_ok_%d\n", safe_name, label_id);
    if (is_left || is_unsigned) {
        fprintf(em->output, "    xor eax, eax\n");
    } else {
        fprintf(em->output, "    sar rax, %d\n", bits - 1);
    }
    fprintf(em->output, "    jmp %s_shift_done_%d\n", safe_name, label_id);
    fprintf(em->output, "%s_shift_ok_%d:\n", safe_name, label_id);
    if (is_left) {
        fprintf(em->output, "    shl rax, cl\n");
    } else if (is_unsigned) {
        fprintf(em->output, "    shr rax, cl\n");
    } else {
        fprintf(em->output, "    sar rax, cl\n");
    }
    fprintf(em->output, "%s_shift_done_%d:\n", safe_name, label_id);
    emit_store_result(em, result, "rax");
}

static void emit_compare(Emitter* em, KrtIROpcode op, KrtIRValue* lhs, KrtIRValue* rhs, KrtIRValue* result) {
    if (!em || !lhs || !rhs || !result) {
        return;
    }
    int is_float_compare = (op >= KRT_IR_FEQ && op <= KRT_IR_FGE) || value_is_float(lhs) || value_is_float(rhs);
    if (is_float_compare) {
        int is_double = value_is_float64(lhs) || value_is_float64(rhs);
        emit_load_float_xmm(em, lhs, 0, is_double);
        emit_load_float_xmm(em, rhs, 1, is_double);
        fprintf(em->output, is_double ? "    ucomisd xmm0, xmm1\n" : "    ucomiss xmm0, xmm1\n");
        switch (op) {
        case KRT_IR_FEQ:
        case KRT_IR_EQ:
            fprintf(em->output, "    sete al\n    setnp r11b\n    and al, r11b\n");
            break;
        case KRT_IR_FNE:
        case KRT_IR_NE:
            fprintf(em->output, "    setne al\n    setp r11b\n    or al, r11b\n");
            break;
        case KRT_IR_FLT:
        case KRT_IR_LT:
            fprintf(em->output, "    setb al\n    setnp r11b\n    and al, r11b\n");
            break;
        case KRT_IR_FLE:
        case KRT_IR_LE:
            fprintf(em->output, "    setbe al\n    setnp r11b\n    and al, r11b\n");
            break;
        case KRT_IR_FGT:
        case KRT_IR_GT:
            fprintf(em->output, "    seta al\n");
            break;
        case KRT_IR_FGE:
        case KRT_IR_GE:
            fprintf(em->output, "    setae al\n");
            break;
        default:
            fprintf(em->output, "    xor eax, eax\n");
            break;
        }
        fprintf(em->output, "    movzx eax, al\n");
        emit_store_result(em, result, "rax");
        return;
    }

    KrtTokenType common = KrtTokenIntegerCommon(lhs->value_type, rhs->value_type);
    if (type_bits(common) == 0) {
        common = TOKEN_UINT64;
    }
    int is_unsigned = type_unsigned(common);
    emit_load_as(em, lhs, "rax", common);
    emit_load_as(em, rhs, "r9", common);
    fprintf(em->output, "    cmp rax, r9\n");
    switch (op) {
    case KRT_IR_EQ:
        fprintf(em->output, "    sete al\n");
        break;
    case KRT_IR_NE:
        fprintf(em->output, "    setne al\n");
        break;
    case KRT_IR_LT:
        fprintf(em->output, is_unsigned ? "    setb al\n" : "    setl al\n");
        break;
    case KRT_IR_LE:
        fprintf(em->output, is_unsigned ? "    setbe al\n" : "    setle al\n");
        break;
    case KRT_IR_GT:
        fprintf(em->output, is_unsigned ? "    seta al\n" : "    setg al\n");
        break;
    case KRT_IR_GE:
        fprintf(em->output, is_unsigned ? "    setae al\n" : "    setge al\n");
        break;
    default:
        fprintf(em->output, "    xor eax, eax\n");
        break;
    }
    fprintf(em->output, "    movzx eax, al\n");
    emit_store_result(em, result, "rax");
}

static void emit_float_binary(Emitter* em, KrtIROpcode op, KrtIRValue* lhs, KrtIRValue* rhs, KrtIRValue* result) {
    if (!em || !lhs || !rhs || !result) {
        return;
    }
    int is_double = value_is_float64(lhs) || value_is_float64(rhs) || value_is_float64(result);
    emit_load_float_xmm(em, lhs, 0, is_double);
    emit_load_float_xmm(em, rhs, 1, is_double);
    const char* mnemonic = NULL;
    switch (op) {
    case KRT_IR_FADD:
        mnemonic = is_double ? "addsd" : "addss";
        break;
    case KRT_IR_FSUB:
        mnemonic = is_double ? "subsd" : "subss";
        break;
    case KRT_IR_FMUL:
        mnemonic = is_double ? "mulsd" : "mulss";
        break;
    default:
        mnemonic = is_double ? "divsd" : "divss";
        break;
    }
    fprintf(em->output, "    %s xmm0, xmm1\n", mnemonic);
    if (is_double && result->value_type == TOKEN_FLOAT32) {
        fprintf(em->output, "    cvtsd2ss xmm0, xmm0\n");
    }
    emit_store_float_result(em, result, 0);
}

static void emit_float_mod(Emitter* em, KrtIRValue* lhs, KrtIRValue* rhs, KrtIRValue* result) {
    if (!em || !lhs || !rhs || !result) {
        return;
    }
    char safe_name[256];
    sanitize_label_name(em->ctx->current_func->name, safe_name, sizeof(safe_name));
    int label_id = em->label_counter++;
    emit_load_float_xmm(em, lhs, 0, 1);
    emit_load_float_xmm(em, rhs, 1, 1);
    fprintf(em->output, "    sub rsp, 16\n");
    fprintf(em->output, "    movsd [rsp], xmm0\n");
    fprintf(em->output, "    movsd [rsp + 8], xmm1\n");
    fprintf(em->output, "    fld qword [rsp + 8]\n");
    fprintf(em->output, "    fld qword [rsp]\n");
    fprintf(em->output, "%s_fmod_%d:\n", safe_name, label_id);
    fprintf(em->output, "    fprem\n");
    fprintf(em->output, "    fnstsw ax\n");
    fprintf(em->output, "    test ah, 4\n");
    fprintf(em->output, "    jnz %s_fmod_%d\n", safe_name, label_id);
    fprintf(em->output, "    fstp qword [rsp]\n");
    fprintf(em->output, "    fstp st0\n");
    fprintf(em->output, "    movsd xmm0, [rsp]\n");
    fprintf(em->output, "    add rsp, 16\n");
    if (result->value_type == TOKEN_FLOAT32) {
        fprintf(em->output, "    cvtsd2ss xmm0, xmm0\n");
    }
    emit_store_float_result(em, result, 0);
}

static void emit_int_to_float(Emitter* em, KrtIRValue* src, KrtTokenType dest_type, KrtIRValue* result) {
    emit_load_value(em, src, "rax");
    int src_bits = type_bits(src->value_type);
    int src_unsigned = type_unsigned(src->value_type);
    int dest_double = dest_type == TOKEN_FLOAT64;
    const char* cvt = dest_double ? "cvtsi2sd" : "cvtsi2ss";
    const char* add = dest_double ? "addsd" : "addss";
    if (src_unsigned && src_bits >= 64) {
        char safe_name[256];
        sanitize_label_name(em->ctx->current_func->name, safe_name, sizeof(safe_name));
        int label_id = em->label_counter++;
        fprintf(em->output, "    test rax, rax\n");
        fprintf(em->output, "    jns %s_u2f_pos_%d\n", safe_name, label_id);
        fprintf(em->output, "    mov r8, rax\n");
        fprintf(em->output, "    and r8d, 1\n");
        fprintf(em->output, "    shr rax, 1\n");
        fprintf(em->output, "    or rax, r8\n");
        fprintf(em->output, "    %s xmm0, rax\n", cvt);
        fprintf(em->output, "    %s xmm0, xmm0\n", add);
        fprintf(em->output, "    jmp %s_u2f_done_%d\n", safe_name, label_id);
        fprintf(em->output, "%s_u2f_pos_%d:\n", safe_name, label_id);
        fprintf(em->output, "    %s xmm0, rax\n", cvt);
        fprintf(em->output, "%s_u2f_done_%d:\n", safe_name, label_id);
    } else {
        fprintf(em->output, "    %s xmm0, rax\n", cvt);
    }
    if (dest_type == TOKEN_FLOAT32) {
        fprintf(em->output, "    movd eax, xmm0\n");
    } else {
        fprintf(em->output, "    movq rax, xmm0\n");
    }
    emit_store_result(em, result, "rax");
}

static void emit_float_to_int(Emitter* em, KrtIRValue* src, KrtTokenType dest_type, KrtIRValue* result) {
    emit_load_float_xmm(em, src, 0, 1);
    int dest_bits = type_bits(dest_type);
    int dest_unsigned = type_unsigned(dest_type);
    if (dest_unsigned && dest_bits >= 64) {
        char safe_name[256];
        sanitize_label_name(em->ctx->current_func->name, safe_name, sizeof(safe_name));
        int label_id = em->label_counter++;
        fprintf(em->output, "    mov r8, 0x43e0000000000000\n");
        fprintf(em->output, "    movq xmm1, r8\n");
        fprintf(em->output, "    ucomisd xmm0, xmm1\n");
        fprintf(em->output, "    jb %s_ftoi_low_%d\n", safe_name, label_id);
        fprintf(em->output, "    subsd xmm0, xmm1\n");
        fprintf(em->output, "    cvttsd2si rax, xmm0\n");
        fprintf(em->output, "    mov r8, 0x8000000000000000\n");
        fprintf(em->output, "    add rax, r8\n");
        fprintf(em->output, "    jmp %s_ftoi_done_%d\n", safe_name, label_id);
        fprintf(em->output, "%s_ftoi_low_%d:\n", safe_name, label_id);
        fprintf(em->output, "    cvttsd2si rax, xmm0\n");
        fprintf(em->output, "%s_ftoi_done_%d:\n", safe_name, label_id);
    } else {
        fprintf(em->output, "    cvttsd2si rax, xmm0\n");
    }
    emit_store_result(em, result, "rax");
}

static void emit_float_to_float(Emitter* em, KrtIRValue* src, KrtTokenType dest_type, KrtIRValue* result) {
    emit_load_value(em, src, "rax");
    if (dest_type != src->value_type) {
        if (dest_type == TOKEN_FLOAT64) {
            fprintf(em->output, "    movd xmm0, eax\n");
            fprintf(em->output, "    cvtss2sd xmm0, xmm0\n");
            fprintf(em->output, "    movq rax, xmm0\n");
        } else {
            fprintf(em->output, "    movq xmm0, rax\n");
            fprintf(em->output, "    cvtsd2ss xmm0, xmm0\n");
            fprintf(em->output, "    movd eax, xmm0\n");
        }
    }
    emit_store_result(em, result, "rax");
}

static void emit_conversion_inst(Emitter* em, KrtIRInst* inst) {
    if (!em || !inst || inst->operand_count < 1) {
        return;
    }
    KrtIRValue* src = &inst->operands[0];
    KrtTokenType dest_type = inst->result.value_type;
    if (type_bits(dest_type) == 0 && !type_is_float(dest_type)) {
        dest_type = src->value_type;
    }
    if (type_bits(dest_type) == 0 && !type_is_float(dest_type)) {
        dest_type = TOKEN_INT64;
    }
    if (dest_type == TOKEN_BOOL) {
        emit_truth_value(em, src);
        fprintf(em->output, "    setne al\n    movzx eax, al\n");
        emit_store_result(em, &inst->result, "rax");
        return;
    }
    if (type_is_float(dest_type)) {
        if (value_is_float(src)) {
            emit_float_to_float(em, src, dest_type, &inst->result);
        } else {
            emit_int_to_float(em, src, dest_type, &inst->result);
        }
        return;
    }
    if (value_is_float(src)) {
        emit_float_to_int(em, src, dest_type, &inst->result);
        return;
    }
    emit_load_value(em, src, "rax");
    if (type_bits(dest_type) > 0) {
        emit_normalize_reg(em->output, dest_type, "rax");
    }
    emit_store_result(em, &inst->result, "rax");
}

static int instruction_value_size(Emitter* em, KrtIRInst* inst, int operand_index, int default_size) {
    if (!inst || operand_index < 0 || operand_index >= inst->operand_count) {
        return default_size;
    }
    KrtIRValue* value = &inst->operands[operand_index];
    if (value->type != KRT_IR_VALUE_IMM) {
        KrtError("X86 backend: access size operand must be an immediate");
        em->ctx->failed = 1;
        return -1;
    }
    double raw = value->data.imm;
    if (!(raw >= 1.0 && raw <= 16.0) || raw != (double)(int)raw) {
        KrtError("X86 backend: invalid access size %g", raw);
        em->ctx->failed = 1;
        return -1;
    }
    int size = (int)raw;
    if (size != 1 && size != 2 && size != 4 && size != 8 && size != 16) {
        KrtError("X86 backend: unsupported access size %d", size);
        em->ctx->failed = 1;
        return -1;
    }
    return size;
}

static void emit_ptr_offset(Emitter* em, KrtIRValue* offset) {
    if (!offset) {
        return;
    }
    if (offset->type != KRT_IR_VALUE_IMM) {
        emit_load_value(em, offset, "rdx");
        return;
    }
    double raw = offset->data.imm;
    if (!(raw >= -9223372036854775808.0 && raw < 9223372036854775808.0)) {
        KrtError("X86 backend: pointer offset is out of range");
        em->ctx->failed = 1;
        return;
    }
    long long value = (long long)raw;
    if ((double)value != raw) {
        KrtError("X86 backend: pointer offset must be an integer");
        em->ctx->failed = 1;
        return;
    }
    if (value == 0) {
        fprintf(em->output, "    xor edx, edx\n");
    } else {
        fprintf(em->output, "    mov rdx, 0x%llx\n", (unsigned long long)value);
    }
}

static void emit_store_width(Emitter* em, const char* mem, int size, const char* reg64) {
    if (size == 1) {
        fprintf(em->output, "    mov byte [%s], %s\n", mem, reg64);
    } else if (size == 2) {
        fprintf(em->output, "    mov word [%s], %s\n", mem, reg64);
    } else if (size == 4) {
        fprintf(em->output, "    mov dword [%s], %s\n", mem, reg64);
    } else {
        fprintf(em->output, "    mov [%s], %s\n", mem, reg64);
    }
}

static void emit_loadptr(Emitter* em, KrtIRInst* inst) {
    if (!inst || inst->operand_count < 1) {
        KrtError("X86 LOADPTR expects a base operand");
        em->ctx->failed = 1;
        return;
    }
    int size = instruction_value_size(em, inst, 2, 8);
    if (size < 0) {
        return;
    }
    if (size == 16) {
        KrtError("X86 backend: 128-bit pointer loads are not supported");
        em->ctx->failed = 1;
        return;
    }
    int result_bits = type_bits(inst->result.value_type);
    int is_signed = result_bits > 0 && !type_unsigned(inst->result.value_type);
    emit_load_value(em, &inst->operands[0], "rcx");
    const char* mem = "[rcx]";
    if (inst->operand_count >= 2) {
        emit_ptr_offset(em, &inst->operands[1]);
        if (em->ctx->failed) {
            return;
        }
        mem = "[rcx + rdx]";
    }
    if (size == 1) {
        fprintf(em->output, is_signed ? "    movsx rax, byte %s\n" : "    movzx rax, byte %s\n", mem);
    } else if (size == 2) {
        fprintf(em->output, is_signed ? "    movsx rax, word %s\n" : "    movzx rax, word %s\n", mem);
    } else if (size == 4) {
        fprintf(em->output, is_signed ? "    movsxd rax, dword %s\n" : "    mov eax, dword %s\n", mem);
    } else {
        fprintf(em->output, "    mov rax, %s\n", mem);
    }
    emit_store_result(em, &inst->result, "rax");
}

static void emit_storeptr(Emitter* em, KrtIRInst* inst) {
    if (!inst || inst->operand_count < 3) {
        KrtError("X86 STOREPTR expects base, offset and value operands");
        em->ctx->failed = 1;
        return;
    }
    if (inst->operands[2].type == KRT_IR_VALUE_VOID) {
        KrtError("X86 STOREPTR expects a non-void value operand");
        em->ctx->failed = 1;
        return;
    }
    int size = instruction_value_size(em, inst, 3, 8);
    if (size < 0) {
        return;
    }
    if (size == 16) {
        KrtError("X86 backend: 128-bit pointer stores are not supported");
        em->ctx->failed = 1;
        return;
    }
    emit_load_value(em, &inst->operands[0], "rcx");
    emit_ptr_offset(em, &inst->operands[1]);
    if (em->ctx->failed) {
        return;
    }
    emit_load_value(em, &inst->operands[2], "rax");
    emit_store_width(em, "rcx + rdx", size, size == 1 ? "al" : (size == 2 ? "ax" : (size == 4 ? "eax" : "rax")));
}

static void emit_array_store(Emitter* em, KrtIRInst* inst) {
    if (!inst || inst->operand_count < 3) {
        KrtError("X86 ARRAY_STORE expects array, index and value operands");
        em->ctx->failed = 1;
        return;
    }
    int size = instruction_value_size(em, inst, 3, 8);
    if (size < 0) {
        return;
    }
    if (size == 16) {
        KrtError("X86 backend: 128-bit array stores are not supported");
        em->ctx->failed = 1;
        return;
    }
    emit_load_value(em, &inst->operands[0], "rcx");
    emit_load_value(em, &inst->operands[1], "rdx");
    emit_load_value(em, &inst->operands[2], "rax");
    if (size != 1) {
        fprintf(em->output, "    imul rdx, rdx, %d\n", size);
    }
    emit_store_width(em, "rcx + rdx", size, size == 1 ? "al" : (size == 2 ? "ax" : (size == 4 ? "eax" : "rax")));
}

static void emit_load(Emitter* em, KrtIRValue* var, KrtIRValue* result) {
    if (!em || !var || !result) {
        return;
    }
    emit_load_value(em, var, "rax");
    emit_store_result(em, result, "rax");
}

static void emit_store(Emitter* em, KrtIRValue* var, KrtIRValue* value) {
    if (!em || !var || !value) {
        return;
    }
    emit_load_value(em, value, "rax");
    if (var->type == KRT_IR_VALUE_VAR) {
        emit_store_result(em, var, "rax");
    } else if (var->type == KRT_IR_VALUE_ARG) {
        emit_store_result(em, var, "rax");
    } else {
        KrtError("X86 STORE expects a variable or argument target");
        em->ctx->failed = 1;
    }
}

static void emit_syscall(Emitter* em, KrtIRInst* inst) {
    if (!inst || inst->operand_count < 1) {
        KrtError("X86 SYSCALL expects a syscall number");
        em->ctx->failed = 1;
        return;
    }
#ifdef _WIN32
    KrtError("X86 backend: SYSCALL is only supported on Linux targets");
    em->ctx->failed = 1;
#else
    static const char* syscall_arg_regs[] = {"rdi", "rsi", "rdx", "r10", "r8", "r9"};
    int arg_count = inst->operand_count - 1;
    if (arg_count > 6) {
        KrtError("X86 SYSCALL supports at most 6 arguments (got %d)", arg_count);
        em->ctx->failed = 1;
        arg_count = 6;
    }
    fprintf(em->output, "    push r10\n");
    emit_load_value(em, &inst->operands[0], "rax");
    for (int i = 0; i < arg_count; i++) {
        if (i == 3) {
            continue;
        }
        emit_load_value(em, &inst->operands[i + 1], syscall_arg_regs[i]);
    }
    if (arg_count > 3) {
        emit_load_value(em, &inst->operands[4], "r10");
    }
    fprintf(em->output, "    syscall\n");
    fprintf(em->output, "    pop r10\n");
    if (inst->result.type != KRT_IR_VALUE_VOID) {
        emit_store_result(em, &inst->result, "rax");
    }
#endif
}

static const char* g_runtime_externs[] = {
    "exit",
    "_print_int",
    "_print_int64",
    "_print_float",
    "_print_string",
    "_println_string",
    "Console__WriteLine",
    "Console__Write",
    "Console__WriteInt",
    "KrtMalloc",
    "KrtFree",
    "KrtRealloc",
    "KrtStrcat",
    "KrtIntToString",
    "KrtDoubleToString",
    "KrtPow",
    "timer_start",
    "timer_start_int",
    "timer_elapsed",
    "timer_elapsed_int",
    "timer_current",
    "timer_current_int",
    "KrtIsInstance",
    "KrtAsInstance",
    "KrtNullCoalesce",
    "KrtNullConditional",
    "KrtCastToInt32",
    "KrtCastToInt64",
    "KrtCastToFloat32",
    "KrtCastToFloat64",
    "KrtCastToBool",
    "KrtCastToString",
    "KrtSizeOfInt32",
    "KrtSizeOfInt64",
    "KrtSizeOfFloat32",
    "KrtSizeOfFloat64",
    "KrtSizeOfPointer",
    "KrtStringConcat",
    "KrtInt32ToString",
    "KrtInt64ToString",
    "KrtFloat32ToString",
    "KrtFloat64ToString",
    "KrtBoolToString",
    "KrtCreateTuple",
    "KrtTupleSetElement",
    "KrtTupleGetElement",
    "KrtLoadPtr",
    "KrtStorePtr",
    "KrtStackAlloc",
    "KrtPinObject",
    "KrtUnpinObject",
    "KrtAwaitTask",
    "KrtCreateTask",
    "KrtCompleteTask",
    "KrtLinqWhere",
    "KrtLinqOrderBy",
    "KrtLinqGroupBy",
    "KrtLinqSelect",
    "KrtCreateDelegate",
    "KrtInvokeDelegate",
    "Monitor_Enter",
    "Monitor_Exit",
    "KrtThrowException",
    "KrtRethrowException",
    "KrtGetGenericStaticField",
    "KrtSetGenericStaticField",
    "KrtClearGenericStaticFields",
    "KrtIsClass",
    "KrtIsStruct",
    "KrtImplementsInterface",
    "KrtInheritsFrom",
    "KrtCheckGenericConstraint",
};

static int x86_runtime_extern_known(const char* name) {
    if (!name) {
        return 0;
    }
    size_t count = sizeof(g_runtime_externs) / sizeof(g_runtime_externs[0]);
    for (size_t i = 0; i < count; i++) {
        if (strcmp(g_runtime_externs[i], name) == 0) {
            return 1;
        }
    }
    return 0;
}

static int x86_module_has_function(KrtIRModule* module, const char* name) {
    if (!module || !name) {
        return 0;
    }
    for (KrtIRFunction* fn = module->functions; fn; fn = fn->next) {
        if (fn->name && strcmp(fn->name, name) == 0) {
            return 1;
        }
    }
    return 0;
}

static int x86_symbol_is_known(CodegenContext* ctx, const char* name) {
    if (!ctx || !name) {
        return 0;
    }
    if (x86_runtime_extern_known(name) || x86_module_has_function(ctx->current_module, name)) {
        return 1;
    }
    return KrtIrModuleFindGlobal(ctx->current_module, name) != NULL;
}

static void emit_referenced_function_externs(FILE* output, KrtIRModule* module) {
    if (!output || !module) {
        return;
    }
    int ref_count = 0;
    for (KrtIRFunction* func = module->functions; func; func = func->next) {
        for (KrtIRBasicBlock* block = func->entry_block; block; block = block->next) {
            for (KrtIRInst* inst = block->first_inst; inst; inst = inst->next) {
                for (int i = 0; i < inst->operand_count; i++) {
                    if (inst->operands[i].type == KRT_IR_VALUE_FUNCTION && inst->operands[i].data.function_name &&
                        inst->operands[i].data.function_name[0]) {
                        ref_count++;
                    }
                }
                if (inst->result.type == KRT_IR_VALUE_FUNCTION && inst->result.data.function_name &&
                    inst->result.data.function_name[0]) {
                    ref_count++;
                }
            }
        }
    }
    if (ref_count <= 0) {
        return;
    }
    const char** refs = backend_allocate_zeroed((size_t)ref_count, sizeof(const char*));
    int refs_used = 0;
    for (KrtIRFunction* func = module->functions; func; func = func->next) {
        for (KrtIRBasicBlock* block = func->entry_block; block; block = block->next) {
            for (KrtIRInst* inst = block->first_inst; inst; inst = inst->next) {
                for (int i = 0; i < inst->operand_count; i++) {
                    if (inst->operands[i].type == KRT_IR_VALUE_FUNCTION && inst->operands[i].data.function_name &&
                        inst->operands[i].data.function_name[0]) {
                        refs[refs_used++] = inst->operands[i].data.function_name;
                    }
                }
                if (inst->result.type == KRT_IR_VALUE_FUNCTION && inst->result.data.function_name &&
                    inst->result.data.function_name[0]) {
                    refs[refs_used++] = inst->result.data.function_name;
                }
            }
        }
    }
    for (int i = 0; i < refs_used; i++) {
        const char* name = refs[i];
        int seen = 0;
        for (int j = 0; j < i; j++) {
            if (strcmp(refs[j], name) == 0) {
                seen = 1;
                break;
            }
        }
        if (seen || x86_module_has_function(module, name) || x86_runtime_extern_known(name) ||
            KrtIrModuleFindGlobal(module, name)) {
            continue;
        }
        fprintf(output, "extern %s\n", name);
    }
    KRT_FREE(refs);
}

static void emit_call(Emitter* em, const char* func_name, KrtIRValue* callee, KrtIRValue* args, int arg_count,
                      KrtIRValue* result) {
    if (!em || (!func_name && !callee) || (arg_count > 0 && !args)) {
        return;
    }
    if (arg_count < 0) {
        arg_count = 0;
    }

    int gp_count = 0;
    int xmm_count = 0;
    int stack_count = 0;
    for (int i = 0; i < arg_count; i++) {
        KrtIRValue* arg = &args[i];
        if (type_is_float(arg->value_type)) {
            if (xmm_count < g_xmm_arg_count) {
                xmm_count++;
            } else {
                stack_count++;
            }
        } else {
            if (gp_count < g_arg_reg_count) {
                gp_count++;
            } else {
                stack_count++;
            }
        }
    }

    int outgoing = X86_SHADOW_SPACE + stack_count * 8;
    const int pushed_bytes = 8;
    if ((pushed_bytes + outgoing) % X86_STACK_ALIGNMENT != 0) {
        outgoing += 8;
    }

    if (callee) {
        emit_load_value(em, callee, "r11");
    }
    fprintf(em->output, "    push r10\n");
    if (outgoing > 0) {
        fprintf(em->output, "    sub rsp, %d\n", outgoing);
    }

    int gp_index = 0;
    int xmm_index = 0;
    int stack_index = 0;
    for (int i = 0; i < arg_count; i++) {
        KrtIRValue* arg = &args[i];
        if (type_is_float(arg->value_type)) {
            if (xmm_index < g_xmm_arg_count) {
                emit_load_float_xmm(em, arg, xmm_index, 1);
                xmm_index++;
            } else {
                emit_load_value(em, arg, "rax");
                if (arg->value_type == TOKEN_FLOAT32) {
                    fprintf(em->output, "    movd xmm15, eax\n");
                    fprintf(em->output, "    cvtss2sd xmm15, xmm15\n");
                    fprintf(em->output, "    movq rax, xmm15\n");
                }
                fprintf(em->output, "    mov [rsp + %d], rax\n", X86_SHADOW_SPACE + stack_index * 8);
                stack_index++;
            }
        } else if (gp_index < g_arg_reg_count) {
            emit_load_value(em, arg, g_arg_regs[gp_index]);
            gp_index++;
        } else {
            emit_load_value(em, arg, "rax");
            fprintf(em->output, "    mov [rsp + %d], rax\n", X86_SHADOW_SPACE + stack_index * 8);
            stack_index++;
        }
    }

    if (callee) {
        fprintf(em->output, "    call r11\n");
    } else {
        const char* actual_func_name = func_name;
        if (strcmp(func_name, "print_string") == 0) {
            actual_func_name = "_print_string";
        } else if (strcmp(func_name, "println_string") == 0) {
            actual_func_name = "_println_string";
        }
        if (!x86_symbol_is_known(em->ctx, actual_func_name)) {
            KRT_WARNING("X86 backend: call to unknown symbol '%s'", actual_func_name);
        }
        fprintf(em->output, "    call %s\n", actual_func_name);
    }

    if (outgoing > 0) {
        fprintf(em->output, "    add rsp, %d\n", outgoing);
    }
    fprintf(em->output, "    pop r10\n");

    if (result && result->type != KRT_IR_VALUE_VOID) {
        if (result->value_type == TOKEN_FLOAT32) {
            fprintf(em->output, "    cvtsd2ss xmm0, xmm0\n");
            fprintf(em->output, "    movd eax, xmm0\n");
        } else if (result->value_type == TOKEN_FLOAT64) {
            fprintf(em->output, "    movq rax, xmm0\n");
        }
        emit_store_result(em, result, "rax");
    }
}

static void emit_return(Emitter* em, KrtIRValue* value) {
    if (!em || !em->ctx->current_func) {
        return;
    }
    KrtIRFunction* func = em->ctx->current_func;
    int is_main = func->name && strcmp(func->name, "main") == 0;
    if (is_main) {
#ifdef _WIN32
        if (value && value->type != KRT_IR_VALUE_VOID) {
            if (value_is_float(value)) {
                emit_load_float_xmm(em, value, 0, 1);
                fprintf(em->output, "    cvttsd2si rcx, xmm0\n");
            } else {
                emit_load_value(em, value, "rcx");
            }
        } else {
            fprintf(em->output, "    xor ecx, ecx\n");
        }
        fprintf(em->output, "    call ExitProcess\n");
#else
        if (value && value->type != KRT_IR_VALUE_VOID) {
            if (value_is_float(value)) {
                emit_load_float_xmm(em, value, 0, 1);
                fprintf(em->output, "    cvttsd2si rdi, xmm0\n");
            } else {
                emit_load_value(em, value, "rdi");
            }
        } else {
            fprintf(em->output, "    xor edi, edi\n");
        }
        fprintf(em->output, "    mov rax, 60\n");
        fprintf(em->output, "    syscall\n");
#endif
        return;
    }

    if (value && value->type != KRT_IR_VALUE_VOID) {
        if (value_is_float(value)) {
            emit_load_float_xmm(em, value, 0, 1);
        } else {
            KrtTokenType return_type = func->return_type;
            if (type_bits(return_type) > 0) {
                emit_load_as(em, value, "rax", return_type);
            } else {
                emit_load_value(em, value, "rax");
            }
        }
    }
    char safe_name[256];
    sanitize_label_name(func->name, safe_name, sizeof(safe_name));
    fprintf(em->output, "    jmp %s_epilogue\n", safe_name);
}

static void emit_instruction(Emitter* em, KrtIRInst* inst) {
    if (!em || !inst) {
        return;
    }
    switch (inst->opcode) {
    case KRT_IR_ADD:
    case KRT_IR_SUB:
    case KRT_IR_MUL:
    case KRT_IR_DIV:
    case KRT_IR_MOD:
    case KRT_IR_AND:
    case KRT_IR_OR:
    case KRT_IR_XOR:
        if (inst->operand_count >= 2) {
            emit_binary_op(em, inst->opcode, &inst->operands[0], &inst->operands[1], &inst->result);
        } else {
            KrtError("X86 binary opcode %d expects two operands", (int)inst->opcode);
            em->ctx->failed = 1;
        }
        break;

    case KRT_IR_LSHIFT:
    case KRT_IR_RSHIFT:
        if (inst->operand_count >= 2) {
            emit_shift(em, inst->opcode, &inst->operands[0], &inst->operands[1], &inst->result);
        } else {
            KrtError("X86 shift opcode %d expects two operands", (int)inst->opcode);
            em->ctx->failed = 1;
        }
        break;

    case KRT_IR_LT:
    case KRT_IR_GT:
    case KRT_IR_EQ:
    case KRT_IR_LE:
    case KRT_IR_GE:
    case KRT_IR_NE:
    case KRT_IR_FEQ:
    case KRT_IR_FNE:
    case KRT_IR_FLT:
    case KRT_IR_FLE:
    case KRT_IR_FGT:
    case KRT_IR_FGE:
        if (inst->operand_count >= 2) {
            emit_compare(em, inst->opcode, &inst->operands[0], &inst->operands[1], &inst->result);
        } else {
            KrtError("X86 comparison opcode %d expects two operands", (int)inst->opcode);
            em->ctx->failed = 1;
        }
        break;

    case KRT_IR_FADD:
    case KRT_IR_FSUB:
    case KRT_IR_FMUL:
    case KRT_IR_FDIV:
        if (inst->operand_count >= 2) {
            emit_float_binary(em, inst->opcode, &inst->operands[0], &inst->operands[1], &inst->result);
        } else {
            KrtError("X86 float opcode %d expects two operands", (int)inst->opcode);
            em->ctx->failed = 1;
        }
        break;

    case KRT_IR_FMOD:
        if (inst->operand_count >= 2) {
            emit_float_mod(em, &inst->operands[0], &inst->operands[1], &inst->result);
        } else {
            KrtError("X86 FMOD expects two operands");
            em->ctx->failed = 1;
        }
        break;

    case KRT_IR_LOAD:
        if (inst->operand_count >= 1) {
            emit_load(em, &inst->operands[0], &inst->result);
        } else {
            KrtError("X86 LOAD expects an operand");
            em->ctx->failed = 1;
        }
        break;

    case KRT_IR_STORE:
        if (inst->operand_count >= 2) {
            emit_store(em, &inst->operands[0], &inst->operands[1]);
        } else {
            KrtError("X86 STORE expects two operands");
            em->ctx->failed = 1;
        }
        break;

    case KRT_IR_BRANCH: {
        KrtIRBasicBlock* block = em->current_block;
        if (!block || inst->operand_count < 1 || block->succ_count < 2 || !block->succs || !block->succs[0] ||
            !block->succs[1]) {
            KrtError("X86 BRANCH requires a condition and two successor blocks");
            em->ctx->failed = 1;
            break;
        }
        emit_truth_value(em, &inst->operands[0]);
        char true_label[2 * X86_MAX_LABEL_LEN];
        char false_label[2 * X86_MAX_LABEL_LEN];
        format_block_label(em, block->succs[0], true_label, sizeof(true_label));
        format_block_label(em, block->succs[1], false_label, sizeof(false_label));
        fprintf(em->output, "    jnz %s\n", true_label);
        fprintf(em->output, "    jmp %s\n", false_label);
        break;
    }

    case KRT_IR_JUMP: {
        KrtIRBasicBlock* block = em->current_block;
        if (!block || block->succ_count < 1 || !block->succs || !block->succs[0]) {
            KrtError("X86 JUMP requires a successor block");
            em->ctx->failed = 1;
            break;
        }
        char target_label[2 * X86_MAX_LABEL_LEN];
        format_block_label(em, block->succs[0], target_label, sizeof(target_label));
        fprintf(em->output, "    jmp %s\n", target_label);
        break;
    }

    case KRT_IR_CALL:
        if (inst->operand_count >= 1) {
            const char* func_name =
                inst->operands[0].type == KRT_IR_VALUE_FUNCTION ? inst->operands[0].data.function_name : NULL;
            if (!func_name) {
                KrtError("X86 CALL is missing its function name");
                em->ctx->failed = 1;
                break;
            }
            emit_call(em, func_name, NULL, inst->operand_count > 1 ? &inst->operands[1] : NULL,
                      inst->operand_count > 1 ? inst->operand_count - 1 : 0, &inst->result);
        } else {
            KrtError("X86 CALL expects at least a function-name operand");
            em->ctx->failed = 1;
        }
        break;

    case KRT_IR_CALL_INDIRECT:
        if (inst->operand_count >= 1) {
            emit_call(em, NULL, &inst->operands[0], inst->operand_count > 1 ? &inst->operands[1] : NULL,
                      inst->operand_count > 1 ? inst->operand_count - 1 : 0, &inst->result);
        } else {
            KrtError("X86 CALL_INDIRECT expects a callee operand");
            em->ctx->failed = 1;
        }
        break;

    case KRT_IR_RETURN:
        if (inst->operand_count >= 1) {
            emit_return(em, &inst->operands[0]);
        } else {
            emit_return(em, NULL);
        }
        break;

    case KRT_IR_IMM:
    case KRT_IR_COPY:
    case KRT_IR_CAST:
        if (inst->operand_count >= 1) {
            emit_conversion_inst(em, inst);
        } else {
            KrtError("X86 conversion opcode %d expects an operand", (int)inst->opcode);
            em->ctx->failed = 1;
        }
        break;

    case KRT_IR_ALLOC:
    case KRT_IR_NOP:
    case KRT_IR_LABEL:
        break;

    case KRT_IR_ARRAY_STORE:
        emit_array_store(em, inst);
        break;

    case KRT_IR_LOADPTR:
        emit_loadptr(em, inst);
        break;

    case KRT_IR_STOREPTR:
        emit_storeptr(em, inst);
        break;

    case KRT_IR_STRCAT:
        if (inst->operand_count >= 2) {
            if (KrtTokenIntegerBits(inst->operands[0].value_type) > 0 ||
                KrtTokenIntegerBits(inst->operands[1].value_type) > 0) {
                KRT_WARNING("X86 STRCAT expects string operands");
            }
            emit_call(em, "KrtStringConcat", NULL, &inst->operands[0], 2, &inst->result);
        } else {
            KrtError("X86 STRCAT expects two operands");
            em->ctx->failed = 1;
        }
        break;

    case KRT_IR_INT_TO_STRING:
        if (inst->operand_count >= 1) {
            if (inst->operands[0].value_type == TOKEN_FLOAT32 || inst->operands[0].value_type == TOKEN_FLOAT64) {
                KRT_WARNING("X86 INT_TO_STRING expects an integer operand");
            }
            emit_call(em, "KrtIntToString", NULL, &inst->operands[0], 1, &inst->result);
        } else {
            KrtError("X86 INT_TO_STRING expects an operand");
            em->ctx->failed = 1;
        }
        break;

    case KRT_IR_DOUBLE_TO_STRING:
        if (inst->operand_count >= 1) {
            if (inst->operands[0].value_type != TOKEN_FLOAT32 && inst->operands[0].value_type != TOKEN_FLOAT64) {
                KRT_WARNING("X86 DOUBLE_TO_STRING expects a floating-point operand");
            }
            emit_call(em, "KrtDoubleToString", NULL, &inst->operands[0], 1, &inst->result);
        } else {
            KrtError("X86 DOUBLE_TO_STRING expects an operand");
            em->ctx->failed = 1;
        }
        break;

    case KRT_IR_POW:
        if (inst->operand_count >= 2) {
            emit_call(em, "KrtPow", NULL, &inst->operands[0], 2, &inst->result);
        } else {
            KrtError("X86 POW expects two operands");
            em->ctx->failed = 1;
        }
        break;

    case KRT_IR_SYSCALL:
        emit_syscall(em, inst);
        break;

    case KRT_IR_PHI:
        KrtError("X86 backend: SSA phi nodes are not supported");
        em->ctx->failed = 1;
        break;

    case KRT_IR_ADDRESS_OF:
        KrtError("X86 backend: ADDRESS_OF requires the KRO/native backend");
        em->ctx->failed = 1;
        break;

    case KRT_IR_STACKALLOC:
        KrtError("X86 backend: STACKALLOC requires the KRO/native backend");
        em->ctx->failed = 1;
        break;

    default:
        KrtError("X86 backend: unsupported IR opcode %d", (int)inst->opcode);
        em->ctx->failed = 1;
        break;
    }
}

static void emit_basic_block(Emitter* em, KrtIRBasicBlock* block) {
    if (!block) {
        return;
    }
    em->current_block = block;
    char label[2 * X86_MAX_LABEL_LEN];
    format_block_label(em, block, label, sizeof(label));
    fprintf(em->output, "%s:\n", label);
    KrtIRInst* inst = block->first_inst;
    while (inst && !em->ctx->failed) {
        emit_instruction(em, inst);
        inst = inst->next;
    }
}

static void emit_function_prologue(FILE* output, CodegenContext* ctx) {
    if (!output || !ctx) {
        return;
    }
    fprintf(output, "    push rbp\n");
    fprintf(output, "    mov rbp, rsp\n");
    fprintf(output, "    and rsp, -16\n");
    if (ctx->stack_size > 0) {
        fprintf(output, "    sub rsp, %d\n", ctx->stack_size);
    }
    for (int i = 0; i < ctx->callee_saved_count; i++) {
        fprintf(output, "    mov [rbp - %d], %s\n", ctx->callee_saved_offsets[i], ctx->callee_saved_used[i]);
    }

    KrtIRFunction* func = ctx->current_func;
    if (func->param_count > 0 && !func->params) {
        KrtError("X86 function '%s' declares %d parameters without a parameter table",
                 func->name ? func->name : "<anonymous>", func->param_count);
        ctx->failed = 1;
    }
    int gp_index = 0;
    int xmm_index = 0;
    int stack_index = 0;
    for (int i = 0; i < func->param_count; i++) {
        KrtIRParam* param = func->params ? &func->params[i] : NULL;
        KrtTokenType param_type = param ? param->type : TOKEN_EOF;
        int is_float = param && !param->is_array && type_is_float(param_type);
        int location = 0;
        int use_reg = 0;
        if (is_float) {
            if (xmm_index < g_xmm_arg_count) {
                location = xmm_index++;
                use_reg = 1;
            } else {
                location = stack_index++;
            }
        } else {
            if (gp_index < g_arg_reg_count) {
                location = gp_index++;
                use_reg = 1;
            } else {
                location = stack_index++;
            }
        }
        if (!param || !param->name) {
            continue;
        }
        int offset = codegen_get_var_offset(ctx, param->name);
        if (offset < 0) {
            KrtError("X86 cannot assign a stack slot for parameter '%s'", param->name);
            ctx->failed = 1;
            continue;
        }
        if (is_float) {
            if (use_reg) {
                if (param_type == TOKEN_FLOAT32) {
                    fprintf(output, "    cvtsd2ss xmm%d, xmm%d\n", location, location);
                    fprintf(output, "    movd eax, xmm%d\n", location);
                } else {
                    fprintf(output, "    movq rax, xmm%d\n", location);
                }
            } else {
                int incoming_offset = 16 + X86_SHADOW_SPACE + location * 8;
                fprintf(output, "    mov rax, [rbp + %d]\n", incoming_offset);
                if (param_type == TOKEN_FLOAT32) {
                    fprintf(output, "    movq xmm15, rax\n");
                    fprintf(output, "    cvtsd2ss xmm15, xmm15\n");
                    fprintf(output, "    movd eax, xmm15\n");
                }
            }
        } else {
            if (use_reg) {
                fprintf(output, "    mov rax, %s\n", g_arg_regs[location]);
            } else {
                int incoming_offset = 16 + X86_SHADOW_SPACE + location * 8;
                fprintf(output, "    mov rax, [rbp + %d]\n", incoming_offset);
            }
            if (param && !param->is_array) {
                emit_normalize_reg(output, param_type, "rax");
            }
        }
        fprintf(output, "    mov [rbp - %d], rax\n", offset);
    }
}

static void emit_function_epilogue(FILE* output, CodegenContext* ctx) {
    if (!output || !ctx) {
        return;
    }
    char safe_name[256];
    sanitize_label_name(ctx->current_func->name, safe_name, sizeof(safe_name));
    fprintf(output, "%s_epilogue:\n", safe_name);
    for (int i = ctx->callee_saved_count - 1; i >= 0; i--) {
        fprintf(output, "    mov %s, [rbp - %d]\n", ctx->callee_saved_used[i], ctx->callee_saved_offsets[i]);
    }
    fprintf(output, "    mov rsp, rbp\n");
    fprintf(output, "    pop rbp\n");
    fprintf(output, "    ret\n");
}

static bool emit_function(FILE* output, KrtIRFunction* func, KrtIRModule* module) {
    if (!func || !func->name || !output) {
        KrtError("X86 backend: invalid function for code generation");
        return false;
    }
    CodegenContext ctx;
    codegen_context_init(&ctx, func, module);
    if (ctx.failed) {
        codegen_context_destroy(&ctx);
        return false;
    }
    Emitter em = {output, &ctx, NULL, 0};

    fprintf(output, "\nglobal %s\n", func->name);
    fprintf(output, "; Function: %s\n", func->name);
    fprintf(output, "%s:\n", func->name);

    emit_function_prologue(output, &ctx);

    KrtIRBasicBlock* block = func->entry_block;
    while (block && !ctx.failed) {
        emit_basic_block(&em, block);
        block = block->next;
    }

    if (!ctx.failed) {
        emit_function_epilogue(output, &ctx);
    }

    bool ok = !ctx.failed;
    codegen_context_destroy(&ctx);
    return ok;
}

static void emit_string_constant(FILE* output, int id, const char* str) {
    fprintf(output, "string_const_%d: db ", id);
    int need_comma = 0;
    for (const unsigned char* p = (const unsigned char*)str; *p; p++) {
        if (need_comma) {
            fprintf(output, ", ");
        }
        need_comma = 1;
        fprintf(output, "%u", (unsigned)*p);
    }
    if (need_comma) {
        fprintf(output, ", ");
    }
    fprintf(output, "0\n");
}

bool KrtX86Generate(FILE* output, KrtIRModule* module) {
    if (!output || !module) {
        return false;
    }

    fprintf(output, "section .data\n\n");
    for (int i = 0; i < module->global_count && module->globals; i++) {
        KrtIRGlobal* global = &module->globals[i];
        if (!global || !global->name || !global->name[0]) {
            continue;
        }
        KrtUInt128 init_value = KrtIrGlobalInitialBits(global);
        unsigned long long bits = (unsigned long long)init_value;
        fprintf(output, "global %s\n", global->name);
        fprintf(output, "%s:\n", global->name);
        fprintf(output, "    dq 0x%llx\n\n", bits);
    }

    fprintf(output, "section .rodata\n");
    for (int i = 0; i < module->string_const_count && module->string_constants; i++) {
        const char* str = module->string_constants[i];
        if (!str) {
            continue;
        }
        emit_string_constant(output, i, str);
    }
    if (module->string_const_count == 0) {
        fprintf(output, "string_const_empty: db 0\n");
    }
    fprintf(output, "\n");

    fprintf(output, "section .text\n\n");

    for (size_t i = 0; i < sizeof(g_runtime_externs) / sizeof(g_runtime_externs[0]); i++) {
        fprintf(output, "extern %s\n", g_runtime_externs[i]);
    }
    emit_referenced_function_externs(output, module);
#ifdef _WIN32
    fprintf(output, "extern ExitProcess\n");
#endif
    fprintf(output, "\n");

    KrtIRFunction* func = module->functions;
    while (func) {
        if (!emit_function(output, func, module)) {
            return false;
        }
        func = func->next;
    }

    if (module->main_function && module->main_function->name && strcmp(module->main_function->name, "main") != 0) {
        fprintf(output, "\nglobal main\n");
        fprintf(output, "; Wrapper: main -> %s\n", module->main_function->name);
        fprintf(output, "main:\n");
        fprintf(output, "    push rbp\n");
        fprintf(output, "    mov rbp, rsp\n");
        fprintf(output, "    and rsp, -16\n");
        fprintf(output, "    call %s\n", module->main_function->name);
#ifdef _WIN32
        fprintf(output, "    mov rcx, rax\n");
        fprintf(output, "    call ExitProcess\n");
#else
        fprintf(output, "    mov rdi, rax\n");
        fprintf(output, "    mov rax, 60\n");
        fprintf(output, "    syscall\n");
#endif
    }
    return true;
}
