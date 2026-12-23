#ifndef KRT_X86_BACKEND_H
#define KRT_X86_BACKEND_H

#include <stdbool.h>
#include <stdio.h>
#include "../../../../Core/Target/KairoteTarget.h"
#include "../../../Middle/Ir/Ir.h"

#define X86_REGISTER_COUNT 14
#define X86_MAX_LABEL_LEN 256
#define X86_STACK_ALIGNMENT KRT_STACK_ALIGNMENT
#ifdef _WIN32
#define X86_SHADOW_SPACE KRT_SHADOW_SPACE_SIZE
#else
#define X86_SHADOW_SPACE 0
#endif
#define X86_MIN_STACK_SIZE 48
#define X86_TEMP_INITIAL_CAPACITY 256
#define X86_TEMP_GROWTH_FACTOR 2

typedef enum { TEMP_LOC_NONE, TEMP_LOC_REGISTER, TEMP_LOC_STACK } TempLocationType;

typedef struct {
    TempLocationType type;
    union {
        const char* reg;
        int offset;
    };
} TempLocation;

typedef struct {
    TempLocation* locations;
    int count;
    int capacity;
    int* usage;
} TempLocationArray;

typedef struct {
    KrtIRFunction* current_func;
    KrtIRModule* current_module;
    TempLocationArray temp_locations;
    int stack_size;
    int temp_stack_base;
    struct {
        char* name;
        int offset;
    }* var_offsets;
    int var_count;
    int var_capacity;
    int next_var_offset;
    const char* callee_saved_used[5];
    int callee_saved_offsets[5];
    int callee_saved_count;
    int failed;
    void* regalloc;
} CodegenContext;

/** @brief Emit x86 assembly for module into output; returns false when code generation fails. */
bool KrtX86Generate(FILE* output, KrtIRModule* module);

/** @brief Initialize register and stack bookkeeping for func. */
void codegen_context_init(CodegenContext* ctx, KrtIRFunction* func, KrtIRModule* module);
/** @brief Release storage owned by ctx. */
void codegen_context_destroy(CodegenContext* ctx);
/** @brief Return mutable storage information for temp_idx. */
TempLocation* codegen_get_temp_location(CodegenContext* ctx, int temp_idx);
/** @brief Record that temp_idx is available in reg. */
void codegen_set_temp_in_register(CodegenContext* ctx, int temp_idx, const char* reg);
/** @brief Record the frame offset containing temp_idx. */
void codegen_set_temp_on_stack(CodegenContext* ctx, int temp_idx, int offset);
/** @brief Return the stack offset for var_name, registered during frame planning. Returns -1 on failure. */
int codegen_get_var_offset(CodegenContext* ctx, const char* var_name);

/** @brief Emit a load of temp_idx into target_reg. */
void codegen_emit_load_temp(FILE* output, CodegenContext* ctx, int temp_idx, const char* target_reg);
/** @brief Emit storage of source_reg as temp_idx. */
void codegen_emit_store_temp(FILE* output, CodegenContext* ctx, int temp_idx, const char* source_reg);
/** @brief Emit a load of var_name into target_reg. */
void codegen_emit_load_var(FILE* output, CodegenContext* ctx, const char* var_name, const char* target_reg);
/** @brief Emit storage of source_reg into var_name. */
void codegen_emit_store_var(FILE* output, CodegenContext* ctx, const char* var_name, const char* source_reg);

#endif
