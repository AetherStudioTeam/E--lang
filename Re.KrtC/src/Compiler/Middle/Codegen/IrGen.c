#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include "../Ir/Ir.h"
#include "../../Compiler.h"
#include "../../../Core/Utils/KrtCommon.h"
#include "../../Frontend/Semantic/SymbolTable.h"
#include "../../Frontend/Semantic/NameMangling.h"
#define KRT_IRGEN_HEAP_HEADER_SIZE 16
static _Thread_local bool g_field_init_active = false;
static _Thread_local KrtIRValue g_field_init_this = {0};
char* krt_ir_mangle_class_method_name(const char* class_name, const char* method_name, KrtTokenType* param_types,
                                      int param_count);
bool irgen_class_derives_from(const KrtIRBuilder* builder, int index, int root);
const ASTNode* irgen_find_method(const KrtIRClassLayout* layout, const char* owner, const char* method,
                                 const char* resolved, int arity);
int irgen_builtin_tag(KrtTokenType token);
bool irgen_is_scalar(KrtSourceType type);
static KrtIRValue krt_ir_generate_expression(KrtIRBuilder* builder, ASTNode* expr);
void KrtIrVarTypePushParameter(KrtIRBuilder* builder, const char* name, int token, int is_array);
KrtTokenType KrtTokenFromTypeName(const char* name);
bool KrtIrExprIsString(KrtIRBuilder* builder, ASTNode* expr);
bool KrtIrExprIsArrayValue(KrtIRBuilder* builder, ASTNode* expr);
KrtTokenType KrtIrArrayExprElementType(KrtIRBuilder* builder, ASTNode* expr);
KrtTokenType KrtIrArrayElementType(KrtIRBuilder* builder, ASTNode* expr);
int KrtIrArrayExprIsManaged(KrtIRBuilder* builder, ASTNode* expr);
KrtIRBasicBlock* KrtIrAllocGuardStart(KrtIRBuilder* builder, KrtIRValue value, const char* tag);
void KrtIrAllocGuardEnd(KrtIRBuilder* builder, KrtIRBasicBlock* end_block);
KrtIRValue KrtIrCheckedArrayIndex(KrtIRBuilder* builder, KrtIRValue base, KrtIRValue index, ASTNode* array_expr,
                                  ASTNode* index_expr);
KrtTokenType KrtIrResultStorageType(const KrtFunctionType* fn);
KrtTokenType KrtIrFunctionDeclReturnType(const ASTNode* stmt);
bool KrtIrCastMaterializesArray(KrtIRBuilder* builder, ASTNode* expr);
int KrtIrSizeFromToken(KrtTokenType t);
KrtIRValue KrtIrSynthStrlen(KrtIRBuilder* builder, KrtIRValue s);
static void krt_ir_generate_statement(KrtIRBuilder* builder, ASTNode* stmt);
static void krt_ir_generate_block(KrtIRBuilder* builder, ASTNode* block);
static KrtIRValue void_val_return(void);
static KrtIRValue convert_to_string_if_needed(KrtIRBuilder* builder, ASTNode* expr_node, KrtIRValue value);
static bool irgen_is_string_expression(KrtIRBuilder* builder, ASTNode* expr);
static KrtIRBasicBlock* irgen_create_block(KrtIRBuilder* builder, const char* label);
static KrtIRValue irgen_box_if_needed(KrtIRBuilder* builder, KrtTokenType target, ASTNode* source, KrtIRValue value);
static KrtIRValue irgen_cast_scalar_value(KrtIRBuilder* builder, KrtIRValue value, KrtTokenType type);
static int krt_ir_check_has_return(ASTNode* node);
static void krt_ir_push_class_context(KrtIRBuilder* builder, const char* class_name);
static void krt_ir_pop_class_context(KrtIRBuilder* builder);
KrtIRValue KrtIrSyscall(KrtIRBuilder* builder, KrtIRValue syscall_num, KrtIRValue* args, int arg_count);
static const char* krt_ir_current_class_context(KrtIRBuilder* builder);
static char* krt_ir_mangle_static_member(const char* class_name, const char* member_name);
static void krt_ir_push_namespace_context(KrtIRBuilder* builder, const char* namespace_name);
static void krt_ir_pop_namespace_context(KrtIRBuilder* builder);
static const char** krt_ir_get_namespace_path(KrtIRBuilder* builder, int* out_count);
/* Linux (arm64/x86-64) syscall numbers and mmap flags used by the runtime. */
#define KRT_IRGEN_SYSCALL_EXIT 60
#define KRT_IRGEN_SYSCALL_MMAP 9
#define KRT_IRGEN_SYSCALL_MUNMAP 11
#define KRT_IRGEN_EXIT_CODE_BOUNDS 70
#define KRT_IRGEN_EXIT_CODE_NULL_RECEIVER 126
#define KRT_IRGEN_MMAP_SHARED 3
#define KRT_IRGEN_MMAP_ANONYMOUS 0x22
static KrtIRFunction* irgen_create_function(KrtIRBuilder* builder, const char* name, KrtIRParam* params,
                                            int param_count, KrtTokenType return_type) {
    KrtIRFunction* func = KrtIrFunctionCreate(builder, name, params, param_count, return_type);
    if (!func) {
        KRT_COMPILE_ERROR("Unable to create function '%s'", name ? name : "<anonymous>");
    }
    return func;
}
static void irgen_set_function_entry(KrtIRBuilder* builder, KrtIRFunction* func) {
    if (!func) {
        KRT_COMPILE_ERROR("Unable to create function");
    }
    builder->current_function = func;
    if (func->entry_block) {
        KrtIrBlockSetCurrent(builder, func->entry_block);
        return;
    }
    char label[64];
    snprintf(label, sizeof(label), "entry_%d", builder->label_counter++);
    KrtIRBasicBlock* entry = irgen_create_block(builder, label);
    if (!entry) {
        KRT_COMPILE_ERROR("Unable to create function entry block");
    }
    func->entry_block = entry;
    KrtIrBlockSetCurrent(builder, entry);
}
static uint64_t irgen_hash_text(const char* text) {
    uint64_t hash = 1469598103934665603ULL;
    if (text) {
        for (const unsigned char* p = (const unsigned char*)text; *p; p++) {
            hash ^= (uint64_t)*p;
            hash *= 1099511628211ULL;
        }
    }
    return hash;
}
static KrtUInt128 irgen_class_tag(const char* name) {
    return (KrtUInt128)(0x40000000ULL | (irgen_hash_text(name) & 0x3fffffffULL));
}
static KrtUInt128 irgen_array_tag(KrtTokenType token, const char* type_name) {
    if (token == TOKEN_STRING) {
        token = TOKEN_TYPE_STRING;
    }
    uint64_t hash = 1469598103934665603ULL;
    hash ^= (uint64_t)token;
    hash *= 1099511628211ULL;
    if (token == TOKEN_IDENTIFIER) {
        hash ^= irgen_hash_text(type_name);
        hash *= 1099511628211ULL;
    }
    return (KrtUInt128)(0x50000000ULL | (hash & 0x0fffffffULL));
}
static KrtUInt128 irgen_function_tag(const KrtFunctionType* fn) {
    uint64_t hash = 1469598103934665603ULL;
    if (fn) {
        KrtTokenType rt = fn->result.token == TOKEN_STRING ? TOKEN_TYPE_STRING : fn->result.token;
        hash ^= (uint64_t)rt;
        hash *= 1099511628211ULL;
        hash ^= (uint64_t)fn->result.pointer_depth;
        hash *= 1099511628211ULL;
        hash ^= (uint64_t)(fn->result.is_ref ? 1 : 0);
        hash *= 1099511628211ULL;
        hash ^= (uint64_t)(fn->result.is_array ? 1 : 0);
        hash *= 1099511628211ULL;
        hash ^= irgen_hash_text(fn->result.type_name);
        hash *= 1099511628211ULL;
        for (int i = 0; fn->parameters && i < fn->parameter_count; i++) {
            KrtSourceType p = fn->parameters[i];
            KrtTokenType pt = p.token == TOKEN_STRING ? TOKEN_TYPE_STRING : p.token;
            hash ^= (uint64_t)pt;
            hash *= 1099511628211ULL;
            hash ^= (uint64_t)p.pointer_depth;
            hash *= 1099511628211ULL;
            hash ^= (uint64_t)(p.is_ref ? 1 : 0);
            hash *= 1099511628211ULL;
            hash ^= (uint64_t)(p.is_array ? 1 : 0);
            hash *= 1099511628211ULL;
            hash ^= irgen_hash_text(p.type_name);
            hash *= 1099511628211ULL;
        }
    }
    return (KrtUInt128)(0x60000000ULL | (hash & 0x0fffffffULL));
}
static KrtTokenType irgen_array_element_type(KrtIRBuilder* builder, ASTNode* expr) {
    if (!expr) {
        return TOKEN_EOF;
    }
    KrtTokenType element = KrtIrArrayElementType(builder, expr);
    if (element != TOKEN_EOF) {
        return element;
    }
    if (!KrtSourceIsPointer(expr->resolved_type) && !expr->resolved_type.is_array &&
        (expr->resolved_type.token == TOKEN_TYPE_STRING || expr->resolved_type.token == TOKEN_STRING)) {
        return TOKEN_CHAR;
    }
    if (expr->type == AST_STRING || expr->type == AST_INTERPOLATED_STRING) {
        return TOKEN_CHAR;
    }
    return TOKEN_EOF;
}
static KrtTokenType irgen_ref_slot_type(KrtIRBuilder* builder, KrtSourceType type) {
    if (type.is_array || type.is_array_parameter || KrtSourceIsPointer(type) || type.function) {
        return TOKEN_UINT64;
    }
    KrtTokenType storage = KrtSourceStorage(type);
    if (storage == TOKEN_OBJECT || storage == TOKEN_TYPE_STRING || storage == TOKEN_STRING ||
        storage == TOKEN_IDENTIFIER || storage == TOKEN_FN) {
        return TOKEN_UINT64;
    }
    if (type.type_name && KrtIrLayoutIsStruct(builder, type.type_name)) {
        return TOKEN_UINT64;
    }
    return storage;
}
static KrtIRBasicBlock* irgen_create_block(KrtIRBuilder* builder, const char* label) {
    KrtIRBasicBlock* block = KrtIrBlockCreate(builder, label);
    return block;
}
static KrtIRBasicBlock* irgen_create_blockf(KrtIRBuilder* builder, const char* prefix) {
    char label[96];
    snprintf(label, sizeof(label), "%s_%d", prefix, builder->label_counter++);
    return irgen_create_block(builder, label);
}
/* Element token for an array expression.  TOKEN_EOF means "not an array, or
 * the element type could not be resolved"; callers must treat that as
 * "unknown stride" and not as a byte count. */
static int irgen_array_element_size(KrtIRBuilder* builder, ASTNode* array_expr) {
    return KrtIrSizeFromToken(irgen_array_element_type(builder, array_expr));
}
/* Only compiler-allocated arrays carry a length header before the data.  A
 * view over a caller-supplied buffer (`(T[])ptr`) does not, so reading that
 * header would fault. */
static int irgen_is_syscall_method(const char* class_name, const char* method_name) {
    return class_name && method_name && strcmp(class_name, "Sys") == 0 && strcmp(method_name, "syscall") == 0;
}
#define KRT_IRGEN_LABEL_BUFFER_SIZE 64
#define KRT_IRGEN_NAME_BUFFER_SIZE 256
#define KRT_IRGEN_MAX_MANGLE_PARAMS 32
#define KRT_IRGEN_POINTER_SIZE 8
#define KRT_IRGEN_DEFAULT_ARRAY_CAPACITY 10
#define KRT_IRGEN_NAMESPACE_STACK_INIT 8
#define KRT_IRGEN_CLASS_STACK_INIT 8
#define KRT_IMM_ZERO(builder) KrtIrImm(builder, 0)
#define KRT_IMM_ONE(builder) KrtIrImm(builder, 1)
#define KRT_IMM_PTR_SIZE(builder) KrtIrImm(builder, KRT_IRGEN_POINTER_SIZE)
#define KRT_IMM_FALSE(builder) KRT_IMM_ZERO(builder)
#define KRT_IMM_TRUE(builder) KRT_IMM_ONE(builder)
#define KRT_IRGEN_ALLOC_ARGS(count) ((KrtIRValue*)KRT_MALLOC((count) * sizeof(KrtIRValue)))
#define KRT_IRGEN_SAFE_FREE(ptr)                                                                                       \
    do {                                                                                                               \
        if (ptr) {                                                                                                     \
            KRT_FREE(ptr);                                                                                             \
            ptr = NULL;                                                                                                \
        }                                                                                                              \
    } while (0)
#define KRT_IRGEN_FREE(ptr) KRT_IRGEN_SAFE_FREE(ptr)
#define KRT_IRGEN_SET_ARG(args, index, value)                                                                          \
    do {                                                                                                               \
        if (args && (index) >= 0) {                                                                                    \
            args[(index)] = (value);                                                                                   \
        }                                                                                                              \
    } while (0)
/* Allocation guard.  `error_return` is the caller's invalid value: functions
 * returning a KrtIRValue struct pass void_val_return(), pointer-returning
 * functions pass NULL.  That single convention is intentional. */
#define KRT_IRGEN_CHECK_ALLOC(ptr, error_return)                                                                       \
    do {                                                                                                               \
        if (!(ptr)) {                                                                                                  \
            return (error_return);                                                                                     \
        }                                                                                                              \
    } while (0)
static KrtIRValue irgen_allocate_memory(KrtIRBuilder* builder, KrtIRValue size_val);
static void irgen_ensure_exception_runtime(KrtIRBuilder* builder);
static bool irgen_is_entry_name(const char* name) {
    return name && (!strcmp(name, "main") || !strcmp(name, "_start") || !strcmp(name, "_KrtMainEntry"));
}
static char* krt_ir_mangle_call_function_name(KrtIRBuilder* builder, const char** ns_path, const char* base_name,
                                              ASTNode** call_args, int arg_count);
static KrtIRValue irgen_expr_member_access(KrtIRBuilder* builder, ASTNode* expr);
static KrtIRValue irgen_mark_array_length(KrtIRBuilder* builder, KrtIRValue array, KrtIRValue length);
static void irgen_init_struct_fields(KrtIRBuilder* builder, KrtIRValue object, const char* type_name, int depth);
static void irgen_emit_field_initializers(KrtIRBuilder* builder, const char* class_name, KrtIRValue object);
static KrtIRValue irgen_allocate_array(KrtIRBuilder* builder, ASTNode* length, KrtTokenType element_type) {
    int element_size = KrtIrSizeFromToken(element_type);
    if (!length || !element_size) {
        KrtError("array allocation requires a length and a known element size");
        return KRT_IMM_ZERO(builder);
    }
    // Both heap implementations store the byte count (including the header)
    // in a signed machine word. Validate before narrowing or multiplying.
    uint64_t limit = (INT64_MAX - KRT_IRGEN_HEAP_HEADER_SIZE) / element_size;
    KrtIRValue count = krt_ir_generate_expression(builder, length);
    if (length->type != AST_NUMBER || !length->is_integer_literal || length->integer_value > limit) {
        KrtTokenType source = KrtSourceStorage(length->resolved_type);
        bool wide = KrtTokenIntegerBits(source) > 64 || KrtTokenIntegerBits(count.value_type) > 64;
        bool sign = !KrtTokenIsUnsigned(source);
        KrtTokenType type = wide ? (sign ? TOKEN_INT128 : TOKEN_UINT128) : (sign ? TOKEN_INT64 : TOKEN_UINT64);
        KrtIRValue checked = KrtIrCast(builder, count, type);
        KrtIRValue fits = KrtIrCompare(builder, KRT_IR_LE, checked, KrtIrInteger(limit, type));
        if (sign) {
            KrtIRValue positive = KrtIrCompare(builder, KRT_IR_GE, checked, KrtIrInteger(0, type));
            fits = KrtIrAnd(builder, positive, fits);
        }
        KrtIRBasicBlock* valid = irgen_create_blockf(builder, "array_size_valid");
        KrtIRBasicBlock* fail = irgen_create_blockf(builder, "array_size_fail");
        KrtIrBranch(builder, fits, valid, fail);
        KrtIrBlockSetCurrent(builder, fail);
        KrtIRValue status = KrtIrImm(builder, KRT_IRGEN_EXIT_CODE_BOUNDS);
        KrtIrSyscall(builder, KrtIrImm(builder, KRT_IRGEN_SYSCALL_EXIT), &status, 1);
        KrtIrJump(builder, fail);
        KrtIrBlockSetCurrent(builder, valid);
        count = checked;
    }
    count = KrtIrCast(builder, count, TOKEN_INT64);
    KrtIRValue total = (element_size == 1) ? count : KrtIrMul(builder, count, KrtIrImm(builder, element_size));
    return irgen_mark_array_length(builder, irgen_allocate_memory(builder, total), count);
}
static KrtIRValue irgen_allocate_struct_object(KrtIRBuilder* builder, const char* type_name) {
    int size = KrtIrLayoutGetSize(builder, type_name);
    KrtIRValue object = irgen_allocate_memory(builder, KrtIrImm(builder, size > 0 ? size : 1));
    KrtIRBasicBlock* guard_end = KrtIrAllocGuardStart(builder, object, "struct_object");
    KrtIrStorePtrSized(builder, object, -KRT_IRGEN_HEAP_HEADER_SIZE,
                       KrtIrInteger(irgen_class_tag(type_name), TOKEN_INT64), 8);
    irgen_init_struct_fields(builder, object, type_name, 0);
    KrtIrAllocGuardEnd(builder, guard_end);
    return object;
}
static KrtIRValue irgen_expr_new_array_expression(KrtIRBuilder* builder, ASTNode* expr) {
    const char* element_type = expr->data.new_array_expr.element_type;
    if (expr->data.new_array_expr.type_token != TOKEN_IDENTIFIER || !element_type ||
        !KrtIrLayoutIsStruct(builder, element_type)) {
        return irgen_allocate_array(builder, expr->data.new_array_expr.size, expr->data.new_array_expr.type_token);
    }
    KrtIRValue array = irgen_allocate_array(builder, expr->data.new_array_expr.size, TOKEN_UINT64);
    char index_name[64];
    snprintf(index_name, sizeof(index_name), "__krt_narr_i_%d", builder->label_counter++);
    KrtIRBasicBlock* check = irgen_create_blockf(builder, "struct_array_check");
    KrtIRBasicBlock* body = irgen_create_blockf(builder, "struct_array_body");
    KrtIRBasicBlock* end = irgen_create_blockf(builder, "struct_array_end");
    KrtIrAlloc(builder, index_name);
    KrtIrStore(builder, index_name, KRT_IMM_ZERO(builder));
    KrtIRValue length = KrtIrLoadPtr(builder, array, -KRT_IRGEN_HEAP_HEADER_SIZE);
    KrtIrJump(builder, check);
    KrtIrBlockSetCurrent(builder, check);
    KrtIRValue index = KrtIrLoad(builder, index_name);
    KrtIrBranch(builder, KrtIrCompare(builder, KRT_IR_LT, index, length), body, end);
    KrtIrBlockSetCurrent(builder, body);
    KrtIRValue object = irgen_allocate_struct_object(builder, element_type);
    irgen_emit_field_initializers(builder, element_type, object);
    KrtIRValue current = KrtIrLoad(builder, index_name);
    KrtIrArrayStoreSized(builder, array, current, object, KRT_IRGEN_POINTER_SIZE);
    KrtIrStore(builder, index_name, KrtIrAdd(builder, current, KrtIrImm(builder, 1)));
    KrtIrJump(builder, check);
    KrtIrBlockSetCurrent(builder, end);
    return array;
}
static KrtIRValue irgen_allocate_memory(KrtIRBuilder* builder, KrtIRValue size_val) {
    if (builder->seed_allocate) {
        return KrtIrCall(builder, builder->seed_allocate->name, &size_val, 1);
    }
    const int header_size = KRT_IRGEN_HEAP_HEADER_SIZE;
    char result_name[64];
    snprintf(result_name, sizeof(result_name), "__krt_malloc_result_%d", builder->label_counter++);
    KrtIrAlloc(builder, result_name);
    KrtIrStore(builder, result_name, KrtIrImm(builder, 0));
    KrtIRValue total_size = KrtIrAdd(builder, size_val, KrtIrImm(builder, header_size));
    KrtIRValue mmap_args[6] = {KrtIrImm(builder, 0),
                               total_size,
                               KrtIrImm(builder, KRT_IRGEN_MMAP_SHARED),
                               KrtIrImm(builder, KRT_IRGEN_MMAP_ANONYMOUS),
                               KrtIrImm(builder, -1),
                               KrtIrImm(builder, 0)};
    KrtIRValue allocation = KrtIrSyscall(builder, KrtIrImm(builder, KRT_IRGEN_SYSCALL_MMAP), mmap_args, 6);
    KrtIRBasicBlock* success_block = irgen_create_blockf(builder, "malloc_success");
    KrtIRBasicBlock* failure_block = irgen_create_blockf(builder, "malloc_failure");
    KrtIRBasicBlock* end_block = irgen_create_blockf(builder, "malloc_end");
    KrtIrBranch(builder, KrtIrCompare(builder, KRT_IR_LT, allocation, KrtIrImm(builder, 0)), failure_block,
                success_block);
    KrtIrBlockSetCurrent(builder, failure_block);
    KrtIrJump(builder, end_block);
    KrtIrBlockSetCurrent(builder, success_block);
    KrtIrStorePtr(builder, allocation, header_size - KRT_IRGEN_POINTER_SIZE, total_size);
    KrtIrStore(builder, result_name, KrtIrAdd(builder, allocation, KrtIrImm(builder, header_size)));
    KrtIrJump(builder, end_block);
    KrtIrBlockSetCurrent(builder, end_block);
    return KrtIrLoad(builder, result_name);
}
static KrtIRValue irgen_mark_array_length(KrtIRBuilder* builder, KrtIRValue array, KrtIRValue length) {
    KrtIRBasicBlock* valid = irgen_create_blockf(builder, "array_length_store");
    KrtIRBasicBlock* end = irgen_create_blockf(builder, "array_length_end");
    KrtIrBranch(builder, KrtIrCompare(builder, KRT_IR_EQ, array, KRT_IMM_ZERO(builder)), end, valid);
    KrtIrBlockSetCurrent(builder, valid);
    KrtIrStorePtr(builder, array, -KRT_IRGEN_HEAP_HEADER_SIZE, length);
    KrtIrJump(builder, end);
    KrtIrBlockSetCurrent(builder, end);
    return array;
}
static void irgen_free_memory(KrtIRBuilder* builder, KrtIRValue ptr_val) {
    if (builder->seed_release) {
        KrtIrCall(builder, builder->seed_release->name, &ptr_val, 1);
        return;
    }
    const int header_size = KRT_IRGEN_HEAP_HEADER_SIZE;
    KrtIRBasicBlock* free_block = irgen_create_blockf(builder, "free_release");
    KrtIRBasicBlock* end_block = irgen_create_blockf(builder, "free_end");
    KrtIrBranch(builder, KrtIrCompare(builder, KRT_IR_EQ, ptr_val, KrtIrImm(builder, 0)), end_block, free_block);
    KrtIrBlockSetCurrent(builder, free_block);
    KrtIRValue allocation = KrtIrSub(builder, ptr_val, KrtIrImm(builder, header_size));
    KrtIRValue total_size = KrtIrLoadPtr(builder, allocation, header_size - KRT_IRGEN_POINTER_SIZE);
    KrtIRValue munmap_args[2] = {allocation, total_size};
    KrtIrSyscall(builder, KrtIrImm(builder, KRT_IRGEN_SYSCALL_MUNMAP), munmap_args, 2);
    KrtIrJump(builder, end_block);
    KrtIrBlockSetCurrent(builder, end_block);
}
static KrtIRValue irgen_load_field(KrtIRBuilder* builder, KrtIRValue base, const char* class_name, const char* member) {
    KrtTokenType type = KrtIrLayoutGetType(builder, class_name, member);
    int offset = KrtIrLayoutGetOffset(builder, class_name, member);
    int size = KrtTokenIntegerBits(type) > 64 ? 16 : 8;
    return KrtIrTyped(builder, KrtIrLoadPtrSized(builder, base, offset < 0 ? 0 : offset, size), type);
}
static KrtIRValue irgen_field_address(KrtIRBuilder* builder, KrtIRValue base, const char* class_name,
                                      const char* member) {
    int offset = KrtIrLayoutGetOffset(builder, class_name, member);
    return KrtIrAdd(builder, KrtIrCast(builder, base, TOKEN_UINT64),
                    KrtIrInteger(offset < 0 ? 0 : offset, TOKEN_UINT64));
}
static void irgen_store_field(KrtIRBuilder* builder, KrtIRValue base, const char* class_name, const char* member,
                              KrtIRValue value) {
    KrtTokenType type = KrtIrLayoutGetType(builder, class_name, member);
    int offset = KrtIrLayoutGetOffset(builder, class_name, member);
    if (KrtTokenIntegerBits(type) || type == TOKEN_FLOAT32 || type == TOKEN_FLOAT64 || type == TOKEN_BOOL ||
        type == TOKEN_CHAR) {
        value = irgen_cast_scalar_value(builder, value, type);
    }
    KrtIrStorePtrSized(builder, base, offset < 0 ? 0 : offset, value, KrtTokenIntegerBits(type) > 64 ? 16 : 8);
}
static KrtSourceType irgen_decl_source_type(const ASTNode* stmt) {
    if (!stmt) {
        return (KrtSourceType){0};
    }
    KrtSourceType type = stmt->resolved_type;
    if (!type.token && !type.type_name && !type.pointer_depth && !type.function) {
        type = stmt->declared_type;
    }
    if (stmt->type == AST_VARIABLE_DECLARATION || stmt->type == AST_STATIC_VARIABLE_DECLARATION) {
        if (!type.token) {
            type.token = stmt->data.variable_decl.type;
        }
        if (!type.type_name && stmt->data.variable_decl.template_instantiation_type) {
            type.type_name = stmt->data.variable_decl.template_instantiation_type;
        }
        if (stmt->data.variable_decl.is_array || stmt->data.variable_decl.array_size) {
            type.is_array = true;
        }
    }
    return type;
}
static const char* irgen_struct_type_name(KrtIRBuilder* builder, KrtSourceType type) {
    if (!builder || !type.type_name || KrtSourceIsPointer(type) || type.is_array) {
        return NULL;
    }
    return KrtIrLayoutIsStruct(builder, type.type_name) ? type.type_name : NULL;
}
static bool irgen_type_is_interface(KrtIRBuilder* builder, KrtSourceType type) {
    if (!builder || !type.type_name || KrtSourceIsPointer(type) || type.is_array) {
        return false;
    }
    int index = KrtIrLayoutFindIndex(builder, type.type_name);
    if (index < 0) {
        return false;
    }
    const ASTNode* decl = builder->layouts[index].declaration;
    return decl && decl->type == AST_CLASS_DECLARATION && decl->data.class_decl.declaration_kind == 2;
}
static KrtIRValue irgen_clone_struct_depth(KrtIRBuilder* builder, KrtIRValue src, const char* type_name, int depth) {
    int size = KrtIrLayoutGetSize(builder, type_name);
    if (size <= 0) {
        size = 1;
    }
    char src_slot[64];
    snprintf(src_slot, sizeof(src_slot), "__krt_ssrc_%d", builder->label_counter++);
    KrtIrVarTypePush(builder, src_slot, TOKEN_UINT64, 0);
    KrtIrAlloc(builder, src_slot);
    KrtIrStore(builder, src_slot, KrtIrCast(builder, src, TOKEN_UINT64));
    KrtIRValue src_ptr = KrtIrLoad(builder, src_slot);
    char slot[64];
    snprintf(slot, sizeof(slot), "__krt_scopy_%d", builder->label_counter++);
    KrtIrVarTypePush(builder, slot, TOKEN_UINT64, 0);
    KrtIrAlloc(builder, slot);
    KrtIrStore(builder, slot, KRT_IMM_ZERO(builder));
    int id = builder->label_counter++;
    char present_label[64], end_label[64];
    snprintf(present_label, sizeof(present_label), "struct_copy_present_%d", id);
    snprintf(end_label, sizeof(end_label), "struct_copy_end_%d", id);
    KrtIRBasicBlock* present = irgen_create_block(builder, present_label);
    KrtIRBasicBlock* end = irgen_create_block(builder, end_label);
    KrtIrBranch(builder, KrtIrCompare(builder, KRT_IR_NE, src_ptr, KrtIrInteger(0, TOKEN_UINT64)), present, end);
    KrtIrBlockSetCurrent(builder, present);
    char dst_slot[64];
    snprintf(dst_slot, sizeof(dst_slot), "__krt_sdst_%d", builder->label_counter++);
    KrtIrVarTypePush(builder, dst_slot, TOKEN_UINT64, 0);
    KrtIrAlloc(builder, dst_slot);
    KrtIrStore(builder, dst_slot, irgen_allocate_memory(builder, KrtIrImm(builder, size)));
    KrtIRValue dst = KrtIrLoad(builder, dst_slot);
    KrtIRBasicBlock* guard_end = KrtIrAllocGuardStart(builder, dst, "struct_copy");
    KrtIrStorePtrSized(builder, dst, -KRT_IRGEN_HEAP_HEADER_SIZE, KrtIrInteger(irgen_class_tag(type_name), TOKEN_INT64),
                       8);
    int offset = 0;
    for (; offset + 8 <= size; offset += 8) {
        KrtIRValue chunk = KrtIrLoadPtrSized(builder, src_ptr, offset, 8);
        KrtIrStorePtrSized(builder, dst, offset, chunk, 8);
    }
    for (; offset < size; offset++) {
        KrtIRValue byte = KrtIrLoadPtrSized(builder, src_ptr, offset, 1);
        KrtIrStorePtrSized(builder, dst, offset, byte, 1);
    }
    if (depth < 32) {
        int index = KrtIrLayoutFindIndex(builder, type_name);
        const ASTNode* body = index >= 0 && builder->layouts[index].declaration
                                  ? builder->layouts[index].declaration->data.class_decl.body
                                  : NULL;
        if (body && body->type == AST_BLOCK) {
            for (int i = 0; i < body->data.block.statement_count; i++) {
                const ASTNode* member = body->data.block.statements[i];
                if (member && member->type == AST_ACCESS_MODIFIER) {
                    member = member->data.access_modifier.member;
                }
                if (!member || member->type != AST_VARIABLE_DECLARATION || !member->data.variable_decl.name) {
                    continue;
                }
                const char* nested = irgen_struct_type_name(builder, irgen_decl_source_type(member));
                if (!nested) {
                    continue;
                }
                int field_offset = KrtIrLayoutGetOffset(builder, type_name, member->data.variable_decl.name);
                if (field_offset < 0) {
                    continue;
                }
                KrtIRValue nested_src = KrtIrLoadPtrSized(builder, src_ptr, field_offset, 8);
                KrtIRValue nested_copy = irgen_clone_struct_depth(builder, nested_src, nested, depth + 1);
                KrtIrStorePtrSized(builder, KrtIrLoad(builder, dst_slot), field_offset, nested_copy, 8);
            }
        }
    }
    KrtIrAllocGuardEnd(builder, guard_end);
    KrtIrStore(builder, slot, KrtIrLoad(builder, dst_slot));
    KrtIrJump(builder, end);
    KrtIrBlockSetCurrent(builder, end);
    return KrtIrLoad(builder, slot);
}
static KrtIRValue irgen_clone_struct(KrtIRBuilder* builder, KrtIRValue src, const char* type_name) {
    return irgen_clone_struct_depth(builder, src, type_name, 0);
}
static void irgen_init_struct_fields(KrtIRBuilder* builder, KrtIRValue object, const char* type_name, int depth) {
    if (!builder || !type_name || depth > 32) {
        return;
    }
    int index = KrtIrLayoutFindIndex(builder, type_name);
    const ASTNode* body = index >= 0 && builder->layouts[index].declaration
                              ? builder->layouts[index].declaration->data.class_decl.body
                              : NULL;
    if (!body || body->type != AST_BLOCK) {
        return;
    }
    char obj_slot[64];
    snprintf(obj_slot, sizeof(obj_slot), "__krt_sinit_%d", builder->label_counter++);
    KrtIrVarTypePush(builder, obj_slot, TOKEN_UINT64, 0);
    KrtIrAlloc(builder, obj_slot);
    KrtIrStore(builder, obj_slot, KrtIrCast(builder, object, TOKEN_UINT64));
    for (int i = 0; i < body->data.block.statement_count; i++) {
        const ASTNode* member = body->data.block.statements[i];
        if (member && member->type == AST_ACCESS_MODIFIER) {
            member = member->data.access_modifier.member;
        }
        if (!member || member->type != AST_VARIABLE_DECLARATION || !member->data.variable_decl.name) {
            continue;
        }
        const char* nested = irgen_struct_type_name(builder, irgen_decl_source_type(member));
        if (!nested) {
            continue;
        }
        int offset = KrtIrLayoutGetOffset(builder, type_name, member->data.variable_decl.name);
        if (offset < 0) {
            continue;
        }
        int nested_size = KrtIrLayoutGetSize(builder, nested);
        if (nested_size <= 0) {
            nested_size = 1;
        }
        char nested_slot[64];
        snprintf(nested_slot, sizeof(nested_slot), "__krt_sfield_%d", builder->label_counter++);
        KrtIrVarTypePush(builder, nested_slot, TOKEN_UINT64, 0);
        KrtIrAlloc(builder, nested_slot);
        KrtIrStore(builder, nested_slot, irgen_allocate_memory(builder, KrtIrImm(builder, nested_size)));
        KrtIRValue nested_obj = KrtIrLoad(builder, nested_slot);
        KrtIRBasicBlock* guard_end = KrtIrAllocGuardStart(builder, nested_obj, "struct_field");
        KrtIrStorePtrSized(builder, nested_obj, -KRT_IRGEN_HEAP_HEADER_SIZE,
                           KrtIrInteger(irgen_class_tag(nested), TOKEN_INT64), 8);
        irgen_init_struct_fields(builder, nested_obj, nested, depth + 1);
        KrtIrAllocGuardEnd(builder, guard_end);
        KrtIrStorePtrSized(builder, KrtIrLoad(builder, obj_slot), offset, KrtIrLoad(builder, nested_slot), 8);
    }
}
static bool irgen_is_array_expression(KrtIRBuilder* builder, ASTNode* expr) {
    if (!expr) {
        return false;
    }
    if (expr->resolved_type.is_array) {
        return true;
    }
    if (KrtIrArrayExprElementType(builder, expr) != TOKEN_EOF) {
        return true;
    }
    if (expr->type == AST_BINARY_OPERATION && expr->data.binary_op.operator == TOKEN_NULL_COALESCING) {
        return irgen_is_array_expression(builder, expr->data.binary_op.left) ||
               irgen_is_array_expression(builder, expr->data.binary_op.right);
    }
    if (expr->type == AST_NULL_CONDITIONAL) {
        return expr->data.null_conditional.resolved_is_array;
    }
    if (expr->type == AST_AS_EXPRESSION || expr->type == AST_CAST_EXPRESSION) {
        return expr->declared_type.is_array;
    }
    return false;
}
static void irgen_array_identity(KrtIRBuilder* builder, ASTNode* source, KrtTokenType* out_token,
                                 const char** out_name) {
    *out_token = TOKEN_EOF;
    *out_name = NULL;
    if (!source) {
        return;
    }
    KrtSourceType type = source->resolved_type;
    if (type.is_array) {
        *out_token = type.token;
        *out_name = type.token == TOKEN_IDENTIFIER ? type.type_name : NULL;
        return;
    }
    if (source->type == AST_NEW_ARRAY_EXPRESSION) {
        *out_token = source->data.new_array_expr.type_token;
        *out_name = *out_token == TOKEN_IDENTIFIER ? source->data.new_array_expr.element_type : NULL;
        return;
    }
    if (KrtAstIsArrayView(source)) {
        *out_token = source->data.cast_expr.target_type;
        *out_name = *out_token == TOKEN_IDENTIFIER ? source->declared_type.type_name : NULL;
        return;
    }
    if (source->type == AST_ARRAY_LITERAL && source->data.array_literal.element_count > 0 &&
        source->data.array_literal.elements && source->data.array_literal.elements[0]) {
        KrtSourceType element = source->data.array_literal.elements[0]->resolved_type;
        if (element.pointer_depth && element.token == TOKEN_IDENTIFIER && element.type_name) {
            *out_token = TOKEN_IDENTIFIER;
            *out_name = element.type_name;
        } else {
            *out_token = KrtSourceStorage(element);
            *out_name = *out_token == TOKEN_IDENTIFIER ? element.type_name : NULL;
        }
        return;
    }
    if (source->type == AST_MEMBER_ACCESS && source->data.member_access.resolved_is_array) {
        *out_token = KrtSourceStorage(type);
        *out_name = *out_token == TOKEN_IDENTIFIER ? type.type_name : NULL;
        return;
    }
    if (source->type == AST_IDENTIFIER) {
        int token = 0, is_array = 0;
        if (KrtIrVarTypeFind(builder, source->data.identifier_name, &token, &is_array) && is_array) {
            *out_token = (KrtTokenType)token;
            *out_name = *out_token == TOKEN_IDENTIFIER ? type.type_name : NULL;
            return;
        }
    }
    if (source->type == AST_AS_EXPRESSION || source->type == AST_CAST_EXPRESSION) {
        *out_token = source->declared_type.token;
        *out_name = *out_token == TOKEN_IDENTIFIER ? source->declared_type.type_name : NULL;
        return;
    }
    *out_token = KrtSourceStorage(type);
    *out_name = *out_token == TOKEN_IDENTIFIER ? type.type_name : NULL;
}
static KrtIRValue irgen_box_scalar_value(KrtIRBuilder* builder, KrtTokenType token, KrtIRValue value) {
    int size = KrtTokenIntegerBits(token) > 64 ? 16 : KRT_IRGEN_POINTER_SIZE;
    KrtIRValue box = irgen_allocate_memory(builder, KrtIrImm(builder, size));
    KrtIRBasicBlock* guard_end = KrtIrAllocGuardStart(builder, box, "box");
    KrtIrStorePtrSized(builder, box, 0, value, size);
    KrtIrStorePtr(builder, box, -KRT_IRGEN_HEAP_HEADER_SIZE,
                  KrtIrInteger((KrtUInt128)irgen_builtin_tag(token), TOKEN_INT64));
    KrtIrAllocGuardEnd(builder, guard_end);
    return box;
}
static KrtIRValue irgen_box_string_if_nonnull(KrtIRBuilder* builder, KrtIRValue value) {
    char slot[64];
    snprintf(slot, sizeof(slot), "__krt_sbox_%d", builder->label_counter++);
    KrtIrVarTypePush(builder, slot, TOKEN_UINT64, 0);
    KrtIrAlloc(builder, slot);
    KrtIrStore(builder, slot, KRT_IMM_ZERO(builder));
    int id = builder->label_counter++;
    char present_label[64], end_label[64];
    snprintf(present_label, sizeof(present_label), "string_box_present_%d", id);
    snprintf(end_label, sizeof(end_label), "string_box_end_%d", id);
    KrtIRBasicBlock* present = irgen_create_block(builder, present_label);
    KrtIRBasicBlock* end = irgen_create_block(builder, end_label);
    KrtIRValue ptr = KrtIrCast(builder, value, TOKEN_UINT64);
    KrtIrBranch(builder, KrtIrCompare(builder, KRT_IR_NE, ptr, KrtIrInteger(0, TOKEN_UINT64)), present, end);
    KrtIrBlockSetCurrent(builder, present);
    KrtIRValue box = irgen_allocate_memory(builder, KrtIrImm(builder, KRT_IRGEN_POINTER_SIZE));
    KrtIRBasicBlock* guard_end = KrtIrAllocGuardStart(builder, box, "string_box");
    KrtIrStorePtrSized(builder, box, 0, ptr, KRT_IRGEN_POINTER_SIZE);
    KrtIrStorePtr(builder, box, -KRT_IRGEN_HEAP_HEADER_SIZE,
                  KrtIrInteger((KrtUInt128)irgen_builtin_tag(TOKEN_TYPE_STRING), TOKEN_INT64));
    KrtIrAllocGuardEnd(builder, guard_end);
    KrtIrStore(builder, slot, box);
    KrtIrJump(builder, end);
    KrtIrBlockSetCurrent(builder, end);
    return KrtIrLoad(builder, slot);
}
static KrtIRValue irgen_box_array_value(KrtIRBuilder* builder, ASTNode* source, KrtIRValue value) {
    KrtTokenType token = TOKEN_EOF;
    const char* name = NULL;
    irgen_array_identity(builder, source, &token, &name);
    KrtUInt128 tag = irgen_array_tag(token, name);
    char slot[64];
    snprintf(slot, sizeof(slot), "__krt_abox_%d", builder->label_counter++);
    KrtIrVarTypePush(builder, slot, TOKEN_UINT64, 0);
    KrtIrAlloc(builder, slot);
    KrtIrStore(builder, slot, KRT_IMM_ZERO(builder));
    int id = builder->label_counter++;
    char present_label[64], end_label[64];
    snprintf(present_label, sizeof(present_label), "array_box_present_%d", id);
    snprintf(end_label, sizeof(end_label), "array_box_end_%d", id);
    KrtIRBasicBlock* present = irgen_create_block(builder, present_label);
    KrtIRBasicBlock* end = irgen_create_block(builder, end_label);
    KrtIRValue ptr = KrtIrCast(builder, value, TOKEN_UINT64);
    KrtIrBranch(builder, KrtIrCompare(builder, KRT_IR_NE, ptr, KrtIrInteger(0, TOKEN_UINT64)), present, end);
    KrtIrBlockSetCurrent(builder, present);
    KrtIRValue box = irgen_allocate_memory(builder, KrtIrImm(builder, KRT_IRGEN_POINTER_SIZE));
    KrtIRBasicBlock* guard_end = KrtIrAllocGuardStart(builder, box, "array_box");
    KrtIrStorePtrSized(builder, box, 0, ptr, KRT_IRGEN_POINTER_SIZE);
    KrtIrStorePtr(builder, box, -KRT_IRGEN_HEAP_HEADER_SIZE, KrtIrInteger(tag, TOKEN_INT64));
    KrtIrAllocGuardEnd(builder, guard_end);
    KrtIrStore(builder, slot, box);
    KrtIrJump(builder, end);
    KrtIrBlockSetCurrent(builder, end);
    return KrtIrLoad(builder, slot);
}
static KrtIRValue irgen_box_for_object(KrtIRBuilder* builder, ASTNode* source, KrtIRValue value) {
    if (!source) {
        return value;
    }
    KrtSourceType type = source->resolved_type;
    if (type.token == TOKEN_NULL || type.token == TOKEN_OBJECT) {
        return value;
    }
    if (type.function) {
        return value;
    }
    if (irgen_is_array_expression(builder, source)) {
        return irgen_box_array_value(builder, source, value);
    }
    if (irgen_is_string_expression(builder, source)) {
        return irgen_box_string_if_nonnull(builder, value);
    }
    const char* struct_name = irgen_struct_type_name(builder, type);
    if (struct_name) {
        return irgen_clone_struct(builder, value, struct_name);
    }
    if (irgen_is_scalar(type)) {
        return irgen_box_scalar_value(builder, type.token, value);
    }
    return value;
}
static KrtIRValue irgen_cast_scalar_value(KrtIRBuilder* builder, KrtIRValue value, KrtTokenType type) {
    if (type == TOKEN_CHAR) {
        return KrtIrCast(builder, KrtIrCast(builder, value, TOKEN_UINT8), TOKEN_CHAR);
    }
    return KrtIrCast(builder, value, type);
}
static KrtIRValue irgen_convert_value_for_target(KrtIRBuilder* builder, ASTNode* source, KrtIRValue value,
                                                 KrtSourceType target) {
    if (!source) {
        return value;
    }
    const char* struct_name = irgen_struct_type_name(builder, target);
    if (struct_name) {
        return irgen_clone_struct(builder, value, struct_name);
    }
    if (irgen_type_is_interface(builder, target)) {
        const char* source_struct = irgen_struct_type_name(builder, source->resolved_type);
        if (source_struct) {
            return irgen_clone_struct(builder, value, source_struct);
        }
        return value;
    }
    if (target.token == TOKEN_OBJECT) {
        return irgen_box_for_object(builder, source, value);
    }
    KrtTokenType storage = KrtSourceStorage(target);
    if (!KrtSourceIsPointer(target) && !target.is_array && !target.function &&
        (KrtTokenIntegerBits(storage) || storage == TOKEN_BOOL || storage == TOKEN_CHAR || storage == TOKEN_FLOAT32 ||
         storage == TOKEN_FLOAT64)) {
        return irgen_cast_scalar_value(builder, value, storage);
    }
    return irgen_box_if_needed(builder, storage, source, value);
}
static KrtIRValue irgen_value_for_source_type(KrtIRBuilder* builder, ASTNode* source, KrtSourceType target) {
    if (!source) {
        return KRT_IMM_ZERO(builder);
    }
    KrtIRValue value = krt_ir_generate_expression(builder, source);
    return irgen_convert_value_for_target(builder, source, value, target);
}
static KrtTokenType irgen_cast_result_storage_type(KrtSourceType target) {
    if (target.is_array || target.function || target.token == TOKEN_OBJECT || KrtSourceIsPointer(target) ||
        target.token == TOKEN_TYPE_STRING || target.token == TOKEN_STRING ||
        (target.type_name && !KrtSourceIsPointer(target))) {
        return TOKEN_UINT64;
    }
    return KrtSourceStorage(target);
}
static KrtIRValue irgen_checked_cast_local(KrtIRBuilder* builder, KrtIRValue object, KrtSourceType target, bool test,
                                           const char* binding) {
    char slot[64];
    snprintf(slot, sizeof(slot), "__krt_match_%d", builder->label_counter++);
    KrtIrAlloc(builder, slot);
    KrtIrVarTypePush(builder, slot, test ? TOKEN_BOOL : irgen_cast_result_storage_type(target), 0);
    KrtIrStore(builder, slot, KrtIrImm(builder, 0));
    int id = builder->label_counter++;
    char end_label[64], hit_label[64], check_label[64];
    snprintf(end_label, sizeof(end_label), "match_end_%d", id);
    snprintf(hit_label, sizeof(hit_label), "match_hit_%d", id);
    snprintf(check_label, sizeof(check_label), "match_tag_%d", id);
    KrtIRBasicBlock* end = irgen_create_block(builder, end_label);
    KrtIRBasicBlock* hit = irgen_create_block(builder, hit_label);
    KrtIRValue present = KrtIrCompare(builder, KRT_IR_NE, object, KrtIrImm(builder, 0));
    bool reference_only = target.token == TOKEN_OBJECT || (KrtSourceIsPointer(target) && !target.is_array);
    if (reference_only) {
        KrtIrBranch(builder, present, hit, end);
    } else {
        KrtIRBasicBlock* check = irgen_create_block(builder, check_label);
        KrtIrBranch(builder, present, check, end);
        KrtIrBlockSetCurrent(builder, check);
        KrtIRValue tag = KrtIrLoadPtr(builder, object, -KRT_IRGEN_HEAP_HEADER_SIZE);
        KrtIRValue matched = KrtIrImm(builder, 0);
        bool string_target = target.token == TOKEN_TYPE_STRING || target.token == TOKEN_STRING;
        if (target.is_array) {
            KrtTokenType token = target.token;
            const char* name = token == TOKEN_IDENTIFIER ? target.type_name : NULL;
            matched = KrtIrCompare(builder, KRT_IR_EQ, tag, KrtIrInteger(irgen_array_tag(token, name), TOKEN_INT64));
        } else if (target.function) {
            matched =
                KrtIrCompare(builder, KRT_IR_EQ, tag, KrtIrInteger(irgen_function_tag(target.function), TOKEN_INT64));
        } else if (string_target) {
            matched = KrtIrCompare(builder, KRT_IR_EQ, tag,
                                   KrtIrInteger((KrtUInt128)irgen_builtin_tag(TOKEN_TYPE_STRING), TOKEN_INT64));
        } else if (target.type_name) {
            int root = KrtIrLayoutFindIndex(builder, target.type_name);
            if (root >= 0) {
                for (int i = 0; i < builder->layout_count; i++) {
                    if (!irgen_class_derives_from(builder, i, root)) {
                        continue;
                    }
                    KrtIRValue id_value = KrtIrInteger(irgen_class_tag(builder->layouts[i].class_name), TOKEN_INT64);
                    matched = KrtIrOr(builder, matched, KrtIrCompare(builder, KRT_IR_EQ, tag, id_value));
                }
            } else {
                matched =
                    KrtIrCompare(builder, KRT_IR_EQ, tag, KrtIrInteger(irgen_class_tag(target.type_name), TOKEN_INT64));
            }
        } else {
            matched = KrtIrCompare(builder, KRT_IR_EQ, tag,
                                   KrtIrInteger((KrtUInt128)irgen_builtin_tag(target.token), TOKEN_INT64));
        }
        KrtIrBranch(builder, matched, hit, end);
    }
    KrtIrBlockSetCurrent(builder, hit);
    KrtIRValue value = object;
    bool need_value = !test || binding;
    if (need_value) {
        bool string_target = target.token == TOKEN_TYPE_STRING || target.token == TOKEN_STRING;
        if (reference_only) {
            value = object;
        } else if (target.is_array || string_target) {
            value = KrtIrTyped(builder, KrtIrLoadPtrSized(builder, object, 0, KRT_IRGEN_POINTER_SIZE), TOKEN_UINT64);
        } else if (target.function) {
            value = object;
        } else if (target.type_name) {
            if (KrtIrLayoutIsStruct(builder, target.type_name)) {
                value = irgen_clone_struct(builder, object, target.type_name);
            } else {
                value = object;
            }
        } else if (irgen_is_scalar(target)) {
            int size = KrtTokenIntegerBits(target.token) > 64 ? 16 : KRT_IRGEN_POINTER_SIZE;
            value = KrtIrTyped(builder, KrtIrLoadPtrSized(builder, object, 0, size), target.token);
        }
        if (binding) {
            KrtTokenType bind_token = KrtSourceStorage(target);
            int bind_array = 0;
            if (target.is_array) {
                bind_array = 1;
            } else if (target.function || target.token == TOKEN_OBJECT || KrtSourceIsPointer(target)) {
                bind_token = TOKEN_UINT64;
            } else if (string_target) {
                bind_token = TOKEN_TYPE_STRING;
            } else if (target.type_name) {
                bind_token = TOKEN_IDENTIFIER;
            }
            KrtIrVarTypePush(builder, binding, (int)bind_token, bind_array);
            KrtIrStore(builder, KrtIrVarTypeResolveIRName(builder, binding), value);
        }
    }
    KrtIrStore(builder, slot, test ? KrtIrImm(builder, 1) : value);
    KrtIrJump(builder, end);
    KrtIrBlockSetCurrent(builder, end);
    return KrtIrLoad(builder, slot);
}
/* Layout indices are the runtime class tags for this compilation. The first
 * header word holds the tag. The second holds the allocation size for delete. */
static void irgen_collect_classes(KrtIRBuilder* builder, ASTNode* node) {
    if (!node) {
        return;
    }
    if (node->type == AST_PROGRAM || node->type == AST_BLOCK) {
        for (int i = 0; i < node->data.block.statement_count; i++) {
            irgen_collect_classes(builder, node->data.block.statements[i]);
        }
    } else if (node->type == AST_NAMESPACE_DECLARATION) {
        irgen_collect_classes(builder, node->data.namespace_decl.body);
    } else if (node->type == AST_ACCESS_MODIFIER) {
        irgen_collect_classes(builder, node->data.access_modifier.member);
    } else if (node->type == AST_CLASS_DECLARATION) {
        int index = builder->layout_count;
        KrtIrRegisterClassLayout(builder, node->data.class_decl.name, node->data.class_decl.body,
                                 node->data.class_decl.declaration_kind == 1);
        if (builder->layout_count > index) {
            builder->layouts[index].declaration = node;
            irgen_collect_classes(builder, node->data.class_decl.body);
        }
    }
}
static bool irgen_resolve_base(KrtIRBuilder* builder, int index, int depth) {
    KrtIRClassLayout* layout = &builder->layouts[index];
    const ASTNode* base = layout->declaration ? layout->declaration->data.class_decl.base_class : NULL;
    if (!base || base->type != AST_IDENTIFIER || layout->base_index >= 0) {
        return true;
    }
    if (depth >= builder->layout_count || depth >= 64) {
        KrtError("Cyclic or excessively deep class hierarchy for '%s'", layout->class_name);
        return false;
    }
    int parent = KrtIrLayoutFindIndex(builder, base->data.identifier_name);
    if (parent < 0) {
        return true;
    }
    if (!irgen_resolve_base(builder, parent, depth + 1)) {
        return false;
    }
    layout->base_index = parent;
    layout->size = builder->layouts[parent].size;
    for (int i = 0; i < layout->field_count; i++) {
        KrtIRFieldOffset* field = &layout->fields[i];
        int size = KrtTokenIntegerBits(field->type) > 64 ? 16 : 8;
        layout->size = (layout->size + size - 1) & ~(size - 1);
        field->offset = layout->size;
        layout->size += size;
    }
    return true;
}
static bool irgen_emit_virtual_dispatch(KrtIRBuilder* builder, const char* class_name, const char* method_name,
                                        const char* resolved_mangled, KrtIRValue* iargs, int ac,
                                        KrtIRValue* out_result) {
    int root = KrtIrLayoutFindIndex(builder, class_name);
    if (root < 0 || !resolved_mangled) {
        return false;
    }
    const KrtIRClassLayout* owner = &builder->layouts[root];
    const ASTNode* method = irgen_find_method(owner, class_name, method_name, resolved_mangled, ac);
    if (!method ||
        (!method->data.function_decl.is_virtual && owner->declaration->data.class_decl.declaration_kind != 2)) {
        return false;
    }
    bool root_has_body = method->data.function_decl.body != NULL;
    KrtIRBasicBlock* valid = irgen_create_blockf(builder, "virt_receiver");
    KrtIRBasicBlock* fail = irgen_create_blockf(builder, "virt_null");
    KrtIrBranch(builder, KrtIrCompare(builder, KRT_IR_NE, iargs[0], KRT_IMM_ZERO(builder)), valid, fail);
    KrtIrBlockSetCurrent(builder, fail);
    KrtIRValue status = KrtIrImm(builder, KRT_IRGEN_EXIT_CODE_NULL_RECEIVER);
    KrtIrSyscall(builder, KrtIrImm(builder, KRT_IRGEN_SYSCALL_EXIT), &status, 1);
    KrtIrJump(builder, fail);
    KrtIrBlockSetCurrent(builder, valid);
    char slot[64];
    KrtTokenType result_type = method->data.function_decl.return_type;
    KrtIRBasicBlock* end = NULL;
    KrtIRValue tag = {0};
    KrtIRValue* args = NULL;
    for (int i = 0; i < builder->layout_count; i++) {
        if (i == root || !irgen_class_derives_from(builder, i, root)) {
            continue;
        }
        /* A leaf may inherit the nearest override without declaring its own. */
        int index = i;
        const ASTNode* implementation = NULL;
        while (index != root) {
            implementation = irgen_find_method(&builder->layouts[index], class_name, method_name, resolved_mangled, ac);
            if (implementation && implementation->data.function_decl.body) {
                break;
            }
            index = builder->layouts[index].base_index;
        }
        if (index == root) {
            continue;
        }
        char* name = krt_ir_mangle_class_method_name(builder->layouts[index].class_name, method_name,
                                                     implementation->data.function_decl.parameter_types, ac);
        if (!name) {
            KRT_COMPILE_ERROR("Unable to resolve method '%s'", method_name);
        }
        if (!end) {
            args = KRT_IRGEN_ALLOC_ARGS(ac + 1);
            if (!args) {
                KRT_COMPILE_ERROR("Unable to allocate arguments for '%s'", method_name);
            }
            tag = KrtIrLoadPtr(builder, iargs[0], -KRT_IRGEN_HEAP_HEADER_SIZE);
            snprintf(slot, sizeof(slot), "__krt_virt_%d", builder->label_counter++);
            if (result_type != TOKEN_VOID) {
                KrtIrAlloc(builder, slot);
                KrtIrVarTypePush(builder, slot, result_type, 0);
            }
            end = irgen_create_blockf(builder, "virt_end");
        }
        KrtIRBasicBlock* call = irgen_create_blockf(builder, "virt_call");
        KrtIRBasicBlock* next = irgen_create_blockf(builder, "virt_next");
        KrtIRValue id = KrtIrInteger(irgen_class_tag(builder->layouts[i].class_name), TOKEN_INT64);
        KrtIrBranch(builder, KrtIrCompare(builder, KRT_IR_EQ, tag, id), call, next);
        KrtIrBlockSetCurrent(builder, call);
        /* KrtIrCall converts arguments in place. Each arm needs the original values. */
        memcpy(args, iargs, (size_t)(ac + 1) * sizeof(*args));
        KrtIRValue result = KrtIrCall(builder, name, args, ac + 1);
        KRT_IRGEN_FREE(name);
        if (result_type != TOKEN_VOID) {
            KrtIrStore(builder, slot, result);
        }
        KrtIrJump(builder, end);
        KrtIrBlockSetCurrent(builder, next);
    }
    if (!end) {
        if (root_has_body) {
            return false;
        }
        if (result_type != TOKEN_VOID) {
            snprintf(slot, sizeof(slot), "__krt_virt_%d", builder->label_counter++);
            KrtIrAlloc(builder, slot);
            KrtIrVarTypePush(builder, slot, result_type, 0);
            KrtIrStore(builder, slot, KRT_IMM_ZERO(builder));
            *out_result = KrtIrLoad(builder, slot);
        } else {
            *out_result = void_val_return();
        }
        return true;
    }
    KRT_IRGEN_FREE(args);
    if (root_has_body) {
        KrtIRValue fallback = KrtIrCall(builder, resolved_mangled, iargs, ac + 1);
        if (result_type != TOKEN_VOID) {
            KrtIrStore(builder, slot, fallback);
        }
    } else if (result_type != TOKEN_VOID) {
        KrtIrStore(builder, slot, KRT_IMM_ZERO(builder));
    }
    KrtIrJump(builder, end);
    KrtIrBlockSetCurrent(builder, end);
    *out_result = result_type == TOKEN_VOID ? void_val_return() : KrtIrLoad(builder, slot);
    return true;
}
static KrtIRValue irgen_box_if_needed(KrtIRBuilder* builder, KrtTokenType target, ASTNode* source, KrtIRValue value) {
    if (target != TOKEN_OBJECT || !source) {
        return value;
    }
    return irgen_box_for_object(builder, source, value);
}
static KrtIRValue irgen_value_for_type(KrtIRBuilder* builder, ASTNode* source, KrtTokenType target) {
    KrtIRValue value = irgen_box_if_needed(builder, target, source, krt_ir_generate_expression(builder, source));
    if (KrtTokenIntegerBits(target) || target == TOKEN_BOOL || target == TOKEN_CHAR || target == TOKEN_FLOAT32 ||
        target == TOKEN_FLOAT64) {
        value = irgen_cast_scalar_value(builder, value, target);
    }
    return value;
}
static KrtIRValue irgen_box_string_value(KrtIRBuilder* builder, KrtIRValue value) {
    KrtIRValue box = irgen_allocate_memory(builder, KrtIrImm(builder, KRT_IRGEN_POINTER_SIZE));
    KrtIRBasicBlock* guard_end = KrtIrAllocGuardStart(builder, box, "string_box");
    KrtIrStorePtrSized(builder, box, 0, value, KRT_IRGEN_POINTER_SIZE);
    KrtIrStorePtr(builder, box, -KRT_IRGEN_HEAP_HEADER_SIZE,
                  KrtIrInteger((KrtUInt128)irgen_builtin_tag(TOKEN_TYPE_STRING), TOKEN_INT64));
    KrtIrAllocGuardEnd(builder, guard_end);
    return box;
}
static KrtIRValue irgen_prepare_thrown_value(KrtIRBuilder* builder, ASTNode* expr, KrtIRValue value) {
    if (!expr) {
        return value;
    }
    KrtSourceType type = expr->resolved_type;
    if (type.token == TOKEN_NULL || type.token == TOKEN_OBJECT || type.token == TOKEN_UNKNOWN ||
        type.token == TOKEN_EOF) {
        return value;
    }
    if (!KrtSourceIsPointer(type) && (type.token == TOKEN_STRING || type.token == TOKEN_TYPE_STRING)) {
        return irgen_box_string_value(builder, value);
    }
    if (irgen_is_scalar(type)) {
        return irgen_box_if_needed(builder, TOKEN_OBJECT, expr, value);
    }
    return value;
}
/* Type tests, safe casts and unboxing share the same null and tag checks.
 * Read a scalar payload only after confirming the box's exact type. */
static KrtIRValue irgen_await_task(KrtIRBuilder* builder, KrtIRValue task) {
    /* Single-threaded runtime: there are no pending tasks, so awaiting a value
     * yields the value itself.  No libc and no runtime helper involved. */
    (void)builder;
    return task;
}
/* Evaluate the receiver once. For obj?.field ?? fallback, a zero scalar field
 * is present, whereas a null reference field still needs the fallback. */
static KrtIRValue irgen_nullable_value(KrtIRBuilder* builder, ASTNode* left, ASTNode* fallback) {
    bool guarded = left->type == AST_NULL_CONDITIONAL;
    ASTNode* receiver = guarded ? left->data.null_conditional.expression : left;
    KrtIRValue value = krt_ir_generate_expression(builder, receiver);
    char slot_name[64];
    snprintf(slot_name, sizeof(slot_name), "__krt_nullable_%d", builder->label_counter++);
    KrtIrAlloc(builder, slot_name);
    KrtSourceType result = left->resolved_type;
    if (fallback && result.token == TOKEN_NULL) {
        result = fallback->resolved_type;
    }
    KrtTokenType slot_type = KrtSourceStorage(result);
    if (result.is_array || (guarded && left->data.null_conditional.resolved_is_array) || KrtSourceIsPointer(result) ||
        result.function || irgen_is_array_expression(builder, receiver) ||
        (fallback && irgen_is_array_expression(builder, fallback))) {
        slot_type = TOKEN_UINT64;
    }
    KrtIrVarTypePush(builder, slot_name, slot_type, 0);
    KrtIRBasicBlock* present = irgen_create_blockf(builder, "nullable_present");
    KrtIRBasicBlock* missing = irgen_create_blockf(builder, "nullable_missing");
    KrtIRBasicBlock* end = irgen_create_blockf(builder, "nullable_end");
    KrtIrBranch(builder, KrtIrCompare(builder, KRT_IR_NE, value, KRT_IMM_ZERO(builder)), present, missing);
    KrtIrBlockSetCurrent(builder, present);
    if (guarded) {
        value = irgen_load_field(builder, value, receiver->resolved_type.type_name,
                                 left->data.null_conditional.member_name);
        if (fallback && (!irgen_is_scalar(result) || left->data.null_conditional.resolved_is_array)) {
            KrtIRBasicBlock* non_null = irgen_create_blockf(builder, "nullable_field");
            KrtIrBranch(builder, KrtIrCompare(builder, KRT_IR_NE, value, KRT_IMM_ZERO(builder)), non_null, missing);
            KrtIrBlockSetCurrent(builder, non_null);
        }
    }
    KrtIrStore(builder, slot_name, value);
    KrtIrJump(builder, end);
    KrtIrBlockSetCurrent(builder, missing);
    KrtIrStore(builder, slot_name,
               fallback ? irgen_value_for_type(builder, fallback, slot_type) : KRT_IMM_ZERO(builder));
    KrtIrJump(builder, end);
    KrtIrBlockSetCurrent(builder, end);
    return KrtIrLoad(builder, slot_name);
}
static KrtIRValue irgen_size_of_pointer(KrtIRBuilder* builder) {
    /* A pointer is a machine word; no runtime helper is needed. */
    return KrtIrImm(builder, KRT_IRGEN_POINTER_SIZE);
}
/* ---- C24 浮点类型推断 ---- */
static int irgen_binop_is_float(KrtIRBuilder* builder, ASTNode* expr);
static int irgen_is_float_token(int token) {
    return token == TOKEN_FLOAT64 || token == TOKEN_FLOAT32;
}
/* A comparison produces a boolean even if its operands are floating-point. */
static int irgen_expr_is_float(KrtIRBuilder* builder, ASTNode* node) {
    if (!builder || !node) {
        return 0;
    }
    if (node->resolved_type.token == TOKEN_BOOL || KrtSourceIsPointer(node->resolved_type) ||
        KrtIrArrayExprElementType(builder, node) != TOKEN_EOF) {
        return 0;
    }
    if (node->type == AST_ARRAY_ACCESS) {
        return irgen_is_float_token(irgen_array_element_type(builder, node->data.array_access.array));
    }
    if (irgen_is_float_token(node->resolved_type.token)) {
        return 1;
    }
    if (node->type == AST_IDENTIFIER) {
        int tok = 0, is_arr = 0;
        if (KrtIrVarTypeFind(builder, node->data.identifier_name, &tok, &is_arr)) {
            return irgen_is_float_token(tok);
        }
        return 0;
    }
    /* 二元子表达式按"任一侧浮点即浮点"向上传播 —— 否则 (x*2.0)==5.0 的
     * 外层比较看不到左操作数的浮点性而回落整型路径(C24 首修教训) */
    if (node->type == AST_BINARY_OPERATION) {
        return irgen_binop_is_float(builder, node);
    }
    return 0;
}
static int irgen_binop_is_float(KrtIRBuilder* builder, ASTNode* expr) {
    if (!expr || expr->type != AST_BINARY_OPERATION) {
        return 0;
    }
    return irgen_expr_is_float(builder, expr->data.binary_op.left) ||
           irgen_expr_is_float(builder, expr->data.binary_op.right);
}
static KrtIRValue irgen_float_operand(KrtIRBuilder* builder, ASTNode* node, KrtTokenType precision) {
    KrtIRValue value = krt_ir_generate_expression(builder, node);
    return irgen_is_float_token(value.value_type) ? value : KrtIrCast(builder, value, precision);
}
static KrtTokenType krt_ir_infer_mangle_type(KrtIRBuilder* builder, ASTNode* arg) {
    if (!arg) {
        return TOKEN_INT32;
    }
    if (arg->declared_type.token) {
        return KrtSourceStorage(arg->declared_type);
    }
    if (arg->is_ref_binding) {
        return KrtSourceStorage(arg->resolved_type);
    }
    if (KrtSourceIsPointer(arg->resolved_type)) {
        return TOKEN_UINT64;
    }
    if (arg->type == AST_CALL && arg->function_type) {
        return KrtSourceStorage(arg->function_type->result);
    }
    switch (arg->type) {
    case AST_STRING:
        return TOKEN_TYPE_STRING;
    case AST_BOOLEAN:
        return TOKEN_BOOL;
    case AST_CHAR_LITERAL:
        return TOKEN_CHAR;
    case AST_NUMBER:
        if (!arg->is_integer_literal) {
            return TOKEN_FLOAT64;
        }
        if (arg->integer_value <= INT32_MAX) {
            return TOKEN_INT32;
        }
        if (arg->integer_value <= INT64_MAX) {
            return TOKEN_INT64;
        }
        return arg->integer_value <= KrtIntegerMask(127) ? TOKEN_INT128 : TOKEN_UINT128;
    case AST_CAST_EXPRESSION:
        return arg->data.cast_expr.target_type;
    case AST_MEMBER_ACCESS:
    case AST_NEW_EXPRESSION:
    case AST_THIS:
    case AST_BASE:
    case AST_NULL:
        /* Semantic member binding preserves its declared carrier. In
         * particular, named references must not fall back to int32; named
         * scalar/enum carriers retain their own storage token as well. */
        return arg->resolved_type.token ? KrtSourceStorage(arg->resolved_type) : TOKEN_INT32;
    case AST_UNARY_OPERATION:
        return krt_ir_infer_mangle_type(builder, arg->data.unary_op.operand);
    case AST_ARRAY_ACCESS:
        return irgen_array_element_type(builder, arg->data.array_access.array);
    case AST_BINARY_OPERATION: {
        KrtTokenType left = krt_ir_infer_mangle_type(builder, arg->data.binary_op.left);
        KrtTokenType right = krt_ir_infer_mangle_type(builder, arg->data.binary_op.right);
        switch (arg->data.binary_op.operator) {
        case TOKEN_EQUAL:
        case TOKEN_NOT_EQUAL:
        case TOKEN_LESS:
        case TOKEN_GREATER:
        case TOKEN_LESS_EQUAL:
        case TOKEN_GREATER_EQUAL:
        case TOKEN_AND:
        case TOKEN_OR:
            return TOKEN_BOOL;
        case TOKEN_LSHIFT:
        case TOKEN_RSHIFT:
            return left;
        default:
            if (left == TOKEN_FLOAT64 || right == TOKEN_FLOAT64) {
                return TOKEN_FLOAT64;
            }
            if (left == TOKEN_FLOAT32 || right == TOKEN_FLOAT32) {
                return TOKEN_FLOAT32;
            }
            return KrtTokenIntegerCommon(left, right);
        }
    }
    case AST_TERNARY_OPERATION: {
        KrtTokenType left = krt_ir_infer_mangle_type(builder, arg->data.ternary_op.true_value);
        KrtTokenType right = krt_ir_infer_mangle_type(builder, arg->data.ternary_op.false_value);
        if (left == right || right == TOKEN_NULL) {
            return left;
        }
        if (left == TOKEN_NULL) {
            return right;
        }
        if (left == TOKEN_FLOAT64 || right == TOKEN_FLOAT64) {
            return TOKEN_FLOAT64;
        }
        if (left == TOKEN_FLOAT32 || right == TOKEN_FLOAT32) {
            return TOKEN_FLOAT32;
        }
        return KrtTokenIntegerCommon(left, right);
    }
    case AST_IDENTIFIER:
        if (builder && builder->current_function) {
            for (int i = 0; i < builder->current_function->param_count; i++) {
                if (strcmp(builder->current_function->params[i].name, arg->data.identifier_name) == 0) {
                    return builder->current_function->params[i].type;
                }
            }
        }
        if (builder) {
            int vtok = 0, vis_arr = 0;
            if (KrtIrVarTypeFind(builder, arg->data.identifier_name, &vtok, &vis_arr) && !vis_arr &&
                vtok != TOKEN_EOF) {
                return (KrtTokenType)vtok;
            }
            const char* current_class = krt_ir_current_class_context(builder);
            if (current_class && KrtIrLayoutGetOffset(builder, current_class, arg->data.identifier_name) >= 0) {
                return KrtIrLayoutGetType(builder, current_class, arg->data.identifier_name);
            }
            if (builder->semantic_analyzer) {
                KrtTokenType vt = 0;
                bool varr = false;
                if (symbol_table_query_var_type((SymbolTable*)builder->semantic_analyzer, arg->data.identifier_name,
                                                &vt, &varr) &&
                    !varr && vt != TOKEN_EOF) {
                    return vt;
                }
            }
        }
        return TOKEN_INT32;
    default:
        return TOKEN_INT32;
    }
}
static void krt_ir_fill_param_types_for_mangle(KrtIRBuilder* builder, ASTNode** args, int count, KrtTokenType* out) {
    for (int i = 0; i < count; i++) {
        out[i] = krt_ir_infer_mangle_type(builder, args ? args[i] : NULL);
    }
}
static char* krt_ir_mangle_call_function_name(KrtIRBuilder* builder, const char** ns_path, const char* base_name,
                                              ASTNode** call_args, int arg_count) {
    if (!base_name) {
        return NULL;
    }
    KrtTokenType buf[KRT_IRGEN_MAX_MANGLE_PARAMS];
    int n = arg_count;
    if (n > KRT_IRGEN_MAX_MANGLE_PARAMS) {
        n = KRT_IRGEN_MAX_MANGLE_PARAMS;
    }
    if (n > 0 && call_args) {
        krt_ir_fill_param_types_for_mangle(builder, call_args, n, buf);
        return name_mangle_function(ns_path, base_name, buf, n);
    }
    return name_mangle_function(ns_path, base_name, NULL, 0);
}
static char* krt_ir_mangle_static_member(const char* class_name, const char* member_name) {
    return name_mangle_simple(class_name, member_name);
}
static void krt_ir_push_namespace_context(KrtIRBuilder* builder, const char* namespace_name) {
    if (!builder || !namespace_name) {
        return;
    }
    if (builder->namespace_stack_size >= builder->namespace_stack_capacity) {
        int new_cap = builder->namespace_stack_capacity == 0 ? KRT_IRGEN_NAMESPACE_STACK_INIT
                                                             : builder->namespace_stack_capacity * 2;
        char** new_stack = (char**)KRT_REALLOC(builder->namespace_stack, new_cap * sizeof(char*));
        if (!new_stack) {
            return;
        }
        builder->namespace_stack = new_stack;
        builder->namespace_stack_capacity = new_cap;
    }
    builder->namespace_stack[builder->namespace_stack_size] = KRT_STRDUP(namespace_name);
    builder->namespace_stack_size++;
}
static void krt_ir_pop_namespace_context(KrtIRBuilder* builder) {
    if (!builder || builder->namespace_stack_size <= 0) {
        return;
    }
    builder->namespace_stack_size--;
    if (builder->namespace_stack[builder->namespace_stack_size]) {
        KRT_FREE(builder->namespace_stack[builder->namespace_stack_size]);
        builder->namespace_stack[builder->namespace_stack_size] = NULL;
    }
}
static const char** krt_ir_get_namespace_path(KrtIRBuilder* builder, int* out_count) {
    if (out_count) {
        *out_count = 0;
    }
    if (!builder || builder->namespace_stack_size <= 0) {
        return NULL;
    }
    const char** path = (const char**)KRT_MALLOC(sizeof(const char*) * (size_t)(builder->namespace_stack_size + 1));
    if (!path) {
        return NULL;
    }
    for (int i = 0; i < builder->namespace_stack_size; i++) {
        path[i] = builder->namespace_stack[i];
    }
    path[builder->namespace_stack_size] = NULL;
    if (out_count) {
        *out_count = builder->namespace_stack_size;
    }
    return path;
}
static bool is_string_token(KrtTokenType token) {
    return token == TOKEN_TYPE_STRING || token == TOKEN_STRING;
}
static bool irgen_is_string_expression(KrtIRBuilder* builder, ASTNode* expr) {
    if (!expr) {
        return false;
    }
    if (KrtIrExprIsString(builder, expr)) {
        return true;
    }
    if (!KrtSourceIsPointer(expr->resolved_type) && !expr->resolved_type.is_array &&
        is_string_token(expr->resolved_type.token)) {
        return true;
    }
    if (expr->function_type && !KrtSourceIsPointer(expr->function_type->result) &&
        !expr->function_type->result.is_array && is_string_token(expr->function_type->result.token)) {
        return true;
    }
    return false;
}
static bool is_null_expression(ASTNode* expr) {
    return expr && (expr->type == AST_NULL || expr->resolved_type.token == TOKEN_NULL);
}
static KrtIRValue irgen_synth_strcat(KrtIRBuilder* builder, KrtIRValue a, KrtIRValue b) {
    a = KrtIrCast(builder, a, TOKEN_UINT64);
    b = KrtIrCast(builder, b, TOKEN_UINT64);
    KrtIRValue la = KrtIrSynthStrlen(builder, a);
    KrtIRValue lb = KrtIrSynthStrlen(builder, b);
    KrtIRValue total = KrtIrAdd(builder, KrtIrAdd(builder, la, lb), KrtIrImm(builder, 1));
    KrtIRValue buf = irgen_allocate_memory(builder, total);
    KrtIRBasicBlock* guard_end = KrtIrAllocGuardStart(builder, buf, "strcat");
    {
        char kn[64], cl[64], bl[64], el[64];
        int id = builder->label_counter++;
        snprintf(kn, sizeof(kn), "__cpa_%d", id);
        snprintf(cl, sizeof(cl), "cpa_chk_%d", id);
        snprintf(bl, sizeof(bl), "cpa_body_%d", id);
        snprintf(el, sizeof(el), "cpa_end_%d", id);
        KrtIrAlloc(builder, kn);
        KrtIrStore(builder, kn, KRT_IMM_ZERO(builder));
        KrtIRBasicBlock* chk = irgen_create_block(builder, cl);
        KrtIRBasicBlock* bod = irgen_create_block(builder, bl);
        KrtIRBasicBlock* fin = irgen_create_block(builder, el);
        KrtIrJump(builder, chk);
        KrtIrBlockSetCurrent(builder, chk);
        KrtIRValue k = KrtIrLoad(builder, kn);
        KrtIrBranch(builder, KrtIrCompare(builder, KRT_IR_LT, k, la), bod, fin);
        KrtIrBlockSetCurrent(builder, bod);
        KrtIRValue ca = KrtIrLoadPtrSized(builder, KrtIrAdd(builder, a, k), 0, 1);
        KrtIrArrayStoreSized(builder, buf, k, ca, 1);
        KrtIrStore(builder, kn, KrtIrAdd(builder, k, KrtIrImm(builder, 1)));
        KrtIrJump(builder, chk);
        KrtIrBlockSetCurrent(builder, fin);
    }
    {
        char kn[64], cl[64], bl[64], el[64];
        int id = builder->label_counter++;
        snprintf(kn, sizeof(kn), "__cpb_%d", id);
        snprintf(cl, sizeof(cl), "cpb_chk_%d", id);
        snprintf(bl, sizeof(bl), "cpb_body_%d", id);
        snprintf(el, sizeof(el), "cpb_end_%d", id);
        KrtIrAlloc(builder, kn);
        KrtIrStore(builder, kn, KRT_IMM_ZERO(builder));
        KrtIRBasicBlock* chk = irgen_create_block(builder, cl);
        KrtIRBasicBlock* bod = irgen_create_block(builder, bl);
        KrtIRBasicBlock* fin = irgen_create_block(builder, el);
        KrtIrJump(builder, chk);
        KrtIrBlockSetCurrent(builder, chk);
        KrtIRValue k = KrtIrLoad(builder, kn);
        KrtIrBranch(builder, KrtIrCompare(builder, KRT_IR_LT, k, lb), bod, fin);
        KrtIrBlockSetCurrent(builder, bod);
        KrtIRValue cb = KrtIrLoadPtrSized(builder, KrtIrAdd(builder, b, k), 0, 1);
        KrtIrArrayStoreSized(builder, buf, KrtIrAdd(builder, la, k), cb, 1);
        KrtIrStore(builder, kn, KrtIrAdd(builder, k, KrtIrImm(builder, 1)));
        KrtIrJump(builder, chk);
        KrtIrBlockSetCurrent(builder, fin);
    }
    KrtIrArrayStoreSized(builder, buf, KrtIrAdd(builder, la, lb), KRT_IMM_ZERO(builder), 1);
    KrtIrAllocGuardEnd(builder, guard_end);
    return buf;
}
static KrtIRValue irgen_synth_streq(KrtIRBuilder* builder, KrtIRValue a, KrtIRValue b) {
    char rn[64], in[64];
    char c1[64], c2[64], nb[64], eb[64];
    int id = builder->label_counter++;
    snprintf(rn, sizeof(rn), "__seq_r_%d", id);
    snprintf(in, sizeof(in), "__seq_i_%d", id);
    snprintf(c1, sizeof(c1), "seq_chk_%d", id);
    snprintf(c2, sizeof(c2), "seq_nul_%d", id);
    snprintf(nb, sizeof(nb), "seq_step_%d", id);
    snprintf(eb, sizeof(eb), "seq_end_%d", id);
    a = KrtIrCast(builder, a, TOKEN_UINT64);
    b = KrtIrCast(builder, b, TOKEN_UINT64);
    KrtIrAlloc(builder, rn);
    KrtIrStore(builder, rn, KrtIrImm(builder, 1));
    KrtIrAlloc(builder, in);
    KrtIrStore(builder, in, KRT_IMM_ZERO(builder));
    KrtIRBasicBlock* chk = irgen_create_block(builder, c1);
    KrtIRBasicBlock* nulchk = irgen_create_block(builder, c2);
    KrtIRBasicBlock* step = irgen_create_block(builder, nb);
    KrtIRBasicBlock* neq = irgen_create_blockf(builder, "seq_diff_x");
    KrtIRBasicBlock* end = irgen_create_block(builder, eb);
    KrtIRBasicBlock* left_check = irgen_create_blockf(builder, "seq_left_check");
    KrtIRBasicBlock* right_check = irgen_create_blockf(builder, "seq_right_check");
    /* Equal addresses include two null strings. Never read either null operand. */
    KrtIrBranch(builder, KrtIrCompare(builder, KRT_IR_EQ, a, b), end, left_check);
    KrtIrBlockSetCurrent(builder, left_check);
    KrtIrBranch(builder, KrtIrCompare(builder, KRT_IR_EQ, a, KRT_IMM_ZERO(builder)), neq, right_check);
    KrtIrBlockSetCurrent(builder, right_check);
    KrtIrBranch(builder, KrtIrCompare(builder, KRT_IR_EQ, b, KRT_IMM_ZERO(builder)), neq, chk);
    KrtIrBlockSetCurrent(builder, chk);
    KrtIRValue i0 = KrtIrLoad(builder, in);
    KrtIRValue ca = KrtIrLoadPtrSized(builder, KrtIrAdd(builder, a, i0), 0, 1);
    KrtIRValue cb = KrtIrLoadPtrSized(builder, KrtIrAdd(builder, b, i0), 0, 1);
    KrtIrBranch(builder, KrtIrCompare(builder, KRT_IR_NE, ca, cb), neq, nulchk);
    KrtIrBlockSetCurrent(builder, neq);
    KrtIrStore(builder, rn, KRT_IMM_ZERO(builder));
    KrtIrJump(builder, end);
    KrtIrBlockSetCurrent(builder, nulchk);
    KrtIrBranch(builder, KrtIrCompare(builder, KRT_IR_EQ, ca, KRT_IMM_ZERO(builder)), end, step);
    KrtIrBlockSetCurrent(builder, step);
    KrtIrStore(builder, in, KrtIrAdd(builder, i0, KrtIrImm(builder, 1)));
    KrtIrJump(builder, chk);
    KrtIrBlockSetCurrent(builder, end);
    return KrtIrLoad(builder, rn);
}
static void krt_ir_push_class_context(KrtIRBuilder* builder, const char* class_name) {
    if (!builder || !class_name) {
        return;
    }
    if (builder->class_stack_size >= builder->class_stack_capacity) {
        int new_cap =
            builder->class_stack_capacity == 0 ? KRT_IRGEN_CLASS_STACK_INIT : builder->class_stack_capacity * 2;
        char** new_stack = (char**)KRT_REALLOC(builder->class_name_stack, new_cap * sizeof(char*));
        if (!new_stack) {
            return;
        }
        builder->class_name_stack = new_stack;
        builder->class_stack_capacity = new_cap;
    }
    builder->class_name_stack[builder->class_stack_size] = KRT_STRDUP(class_name);
    builder->class_stack_size++;
}
static void krt_ir_pop_class_context(KrtIRBuilder* builder) {
    if (!builder || builder->class_stack_size <= 0) {
        return;
    }
    builder->class_stack_size--;
    if (builder->class_name_stack[builder->class_stack_size]) {
        KRT_FREE(builder->class_name_stack[builder->class_stack_size]);
        builder->class_name_stack[builder->class_stack_size] = NULL;
    }
}
static const char* krt_ir_current_class_context(KrtIRBuilder* builder) {
    if (!builder || builder->class_stack_size <= 0) {
        return NULL;
    }
    return builder->class_name_stack[builder->class_stack_size - 1];
}
/* Use the same precision for every intermediate as for non-constant code.
 * Keep integer values exact until a floating conversion is actually required. */
static KrtIRValue irgen_constant_cast(KrtIRValue value, KrtTokenType type) {
    if (irgen_is_float_token(type)) {
        double number;
        if (value.type == KRT_IR_VALUE_IMM_F) {
            number = type == TOKEN_FLOAT32 ? (float)value.data.imm : value.data.imm;
        } else {
            KrtUInt128 magnitude = value.data.integer;
            bool negative = !KrtTokenIsUnsigned(value.value_type) && (magnitude >> 127);
            if (negative) {
                magnitude = -magnitude;
            }
            number = type == TOKEN_FLOAT32 ? (double)(float)magnitude : (double)magnitude;
            if (negative) {
                number = -number;
            }
        }
        value = KrtIrImmF(NULL, number);
        value.value_type = type;
        return value;
    }
    if (type == TOKEN_BOOL) {
        bool truth = value.type == KRT_IR_VALUE_IMM_F ? value.data.imm != 0.0 : value.data.integer != 0;
        return KrtIrInteger(truth, type);
    }
    if (value.type == KRT_IR_VALUE_IMM_F) {
        double magnitude = fabs(value.data.imm);
        /* Converting NaN, infinity or 2^128 directly to a host integer is undefined. */
        KrtUInt128 truncated = magnitude < 0x1p128 ? (KrtUInt128)magnitude : 0;
        return KrtIrInteger(value.data.imm < 0 ? -truncated : truncated, type);
    }
    return KrtIrInteger(value.data.integer, type);
}
static bool irgen_float_constant_binary(KrtTokenType op, KrtIRValue lhs, KrtIRValue rhs, KrtIRValue* result) {
    bool single = lhs.value_type != TOKEN_FLOAT64 && rhs.value_type != TOKEN_FLOAT64;
    KrtTokenType type = single ? TOKEN_FLOAT32 : TOKEN_FLOAT64;
    double a = irgen_constant_cast(lhs, type).data.imm;
    double b = irgen_constant_cast(rhs, type).data.imm;
    double number;
    switch (op) {
    case TOKEN_PLUS:
        number = a + b;
        break;
    case TOKEN_MINUS:
        number = a - b;
        break;
    case TOKEN_MULTIPLY:
        number = a * b;
        break;
    case TOKEN_DIVIDE:
        if (b == 0.0) {
            number = a == 0.0 || isnan(a) ? NAN : (signbit(a) != signbit(b) ? -INFINITY : INFINITY);
        } else {
            number = single ? (double)((float)a / (float)b) : a / b;
        }
        break;
    case TOKEN_MODULO:
        number = b == 0.0 || isinf(a) ? NAN : fmod(a, b);
        break;
    case TOKEN_LESS:
    case TOKEN_LESS_EQUAL:
    case TOKEN_GREATER:
    case TOKEN_GREATER_EQUAL:
    case TOKEN_EQUAL:
    case TOKEN_NOT_EQUAL:
        *result = KrtIrInteger((op == TOKEN_LESS && a < b) || (op == TOKEN_LESS_EQUAL && a <= b) ||
                                   (op == TOKEN_GREATER && a > b) || (op == TOKEN_GREATER_EQUAL && a >= b) ||
                                   (op == TOKEN_EQUAL && a == b) || (op == TOKEN_NOT_EQUAL && a != b),
                               TOKEN_BOOL);
        return true;
    default:
        return false;
    }
    *result = irgen_constant_cast(KrtIrImmF(NULL, number), type);
    return true;
}
static bool irgen_numeric_constant(ASTNode* expr, KrtIRValue* result) {
    if (!expr) {
        return false;
    }
    if (expr->type == AST_BOOLEAN) {
        *result = KrtIrInteger(expr->data.boolean_value, TOKEN_BOOL);
        return true;
    }
    if (expr->type == AST_NUMBER) {
        KrtTokenType type = krt_ir_infer_mangle_type(NULL, expr);
        *result = expr->is_integer_literal ? KrtIrInteger(expr->integer_value, type)
                                           : irgen_constant_cast(KrtIrImmF(NULL, expr->data.number_value), type);
        return true;
    }
    if (expr->type == AST_CAST_EXPRESSION) {
        if (!irgen_numeric_constant(expr->data.cast_expr.expression, result)) {
            return false;
        }
        *result = irgen_constant_cast(*result, expr->data.cast_expr.target_type);
        return true;
    }
    if (expr->type == AST_UNARY_OPERATION) {
        if (!irgen_numeric_constant(expr->data.unary_op.operand, result)) {
            return false;
        }
        KrtTokenType op = expr->data.unary_op.operator;
        if (op == TOKEN_NOT) {
            *result = KrtIrInteger(!irgen_constant_cast(*result, TOKEN_BOOL).data.integer, TOKEN_BOOL);
            return true;
        }
        if (result->type == KRT_IR_VALUE_IMM_F) {
            if (op == TOKEN_MINUS) {
                result->data.imm = -result->data.imm;
            }
            return op == TOKEN_MINUS || op == TOKEN_PLUS;
        }
        KrtUInt128 value = result->data.integer;
        if (op == TOKEN_MINUS) {
            if (value == ((KrtUInt128)1 << 127)) {
                result->value_type = TOKEN_INT128;
            }
            value = -value;
        } else if (op == TOKEN_TILDE) {
            value = ~value;
        } else if (op != TOKEN_PLUS) {
            return false;
        }
        *result = KrtIrInteger(value, result->value_type);
        return true;
    }
    if (expr->type == AST_TERNARY_OPERATION) {
        if (!irgen_numeric_constant(expr->data.ternary_op.condition, result)) {
            return false;
        }
        bool take_true = irgen_constant_cast(*result, TOKEN_BOOL).data.integer;
        ASTNode* branch = take_true ? expr->data.ternary_op.true_value : expr->data.ternary_op.false_value;
        if (!irgen_numeric_constant(branch, result)) {
            return false;
        }
        *result = irgen_constant_cast(*result, expr->resolved_type.token);
        return true;
    }
    if (expr->type != AST_BINARY_OPERATION) {
        return false;
    }
    KrtIRValue lhs = {0}, rhs = {0};
    if (!irgen_numeric_constant(expr->data.binary_op.left, &lhs)) {
        return false;
    }
    KrtTokenType token = expr->data.binary_op.operator;
    if (token == TOKEN_AND || token == TOKEN_OR) {
        *result = irgen_constant_cast(lhs, TOKEN_BOOL);
        if ((token == TOKEN_OR) == (result->data.integer != 0)) {
            return true;
        }
        if (!irgen_numeric_constant(expr->data.binary_op.right, &rhs)) {
            return false;
        }
        *result = irgen_constant_cast(rhs, TOKEN_BOOL);
        return true;
    }
    if (!irgen_numeric_constant(expr->data.binary_op.right, &rhs)) {
        return false;
    }
    if (lhs.type == KRT_IR_VALUE_IMM_F || rhs.type == KRT_IR_VALUE_IMM_F) {
        return irgen_float_constant_binary(expr->data.binary_op.operator, lhs, rhs, result);
    }
    KrtIROpcode op;
    switch (expr->data.binary_op.operator) {
    case TOKEN_PLUS:
        op = KRT_IR_ADD;
        break;
    case TOKEN_MINUS:
        op = KRT_IR_SUB;
        break;
    case TOKEN_MULTIPLY:
        op = KRT_IR_MUL;
        break;
    case TOKEN_DIVIDE:
        op = KRT_IR_DIV;
        break;
    case TOKEN_MODULO:
        op = KRT_IR_MOD;
        break;
    case TOKEN_BITWISE_AND:
        op = KRT_IR_AND;
        break;
    case TOKEN_BITWISE_OR:
        op = KRT_IR_OR;
        break;
    case TOKEN_BITWISE_XOR:
        op = KRT_IR_XOR;
        break;
    case TOKEN_LSHIFT:
        op = KRT_IR_LSHIFT;
        break;
    case TOKEN_RSHIFT:
        op = KRT_IR_RSHIFT;
        break;
    case TOKEN_LESS:
        op = KRT_IR_LT;
        break;
    case TOKEN_LESS_EQUAL:
        op = KRT_IR_LE;
        break;
    case TOKEN_GREATER:
        op = KRT_IR_GT;
        break;
    case TOKEN_GREATER_EQUAL:
        op = KRT_IR_GE;
        break;
    case TOKEN_EQUAL:
        op = KRT_IR_EQ;
        break;
    case TOKEN_NOT_EQUAL:
        op = KRT_IR_NE;
        break;
    default:
        return false;
    }
    return KrtIrFoldInteger(op, lhs, rhs, result);
}
static KrtIRValue irgen_address(KrtIRBuilder* builder, ASTNode* operand);
/* Named functions and lambdas use the same callable representation. The
 * first word points at code; a named function has no captured variables. */
static KrtIRValue irgen_function_value(KrtIRBuilder* builder, ASTNode* symbol) {
    KrtIRValue address = irgen_address(builder, symbol);
    KrtIRValue closure = irgen_allocate_memory(builder, KrtIrImm(builder, KRT_IRGEN_POINTER_SIZE));
    KrtIRBasicBlock* guard_end = KrtIrAllocGuardStart(builder, closure, "function_value");
    KrtIrStorePtrSized(builder, closure, 0, address, KRT_IRGEN_POINTER_SIZE);
    KrtIrAllocGuardEnd(builder, guard_end);
    return closure;
}
static int irgen_capture_size(KrtSourceType type) {
    return KrtTokenIntegerBits(KrtSourceStorage(type)) > 64 ? 16 : KRT_IRGEN_POINTER_SIZE;
}
static KrtIRValue irgen_expr_identifier(KrtIRBuilder* builder, ASTNode* expr) {
    const char* var_name = expr->data.identifier_name;
    ASTNode* lambda = builder->current_lambda;
    if (lambda && var_name) {
        int offset = KRT_IRGEN_POINTER_SIZE;
        for (int i = 0; i < lambda->data.lambda_expr.capture_count; i++) {
            KrtSourceType type = lambda->data.lambda_expr.capture_types[i];
            int size = irgen_capture_size(type);
            if (!strcmp(lambda->data.lambda_expr.captures[i], var_name)) {
                KrtIRValue env = KrtIrArg(builder, builder->current_function->param_count - 1);
                return KrtIrTyped(builder, KrtIrLoadPtrSized(builder, env, offset, size), KrtSourceStorage(type));
            }
            offset += size;
        }
    }
    const char* local_name = KrtIrVarTypeResolveIRName(builder, var_name);
    if (strcmp(local_name, var_name)) {
        return KrtIrLoad(builder, local_name);
    }
    if (builder->current_function && builder->current_function->params) {
        for (int i = 0; i < builder->current_function->param_count; i++) {
            if (strcmp(builder->current_function->params[i].name, var_name) == 0) {
                KrtIRValue argument = KrtIrArg(builder, i);
                if (expr->is_ref_binding) {
                    KrtTokenType type = irgen_ref_slot_type(builder, expr->resolved_type);
                    return KrtIrTyped(builder, KrtIrLoadPtrSized(builder, argument, 0, KrtIrSizeFromToken(type)), type);
                }
                return argument;
            }
        }
    }
    const char* current_class = krt_ir_current_class_context(builder);
    if (current_class && expr->is_implicit_field) {
        KrtIRValue base = g_field_init_active ? g_field_init_this : KrtIrArg(builder, 0);
        return irgen_load_field(builder, base, current_class, var_name);
    }
    if (current_class && var_name && !KrtIrVarTypeFind(builder, var_name, NULL, NULL)) {
        char* mangled = krt_ir_mangle_static_member(current_class, var_name);
        if (mangled) {
            KrtIRGlobal* global = KrtIrModuleFindGlobal(builder->module, mangled);
            if (global) {
                KrtIRValue v = KrtIrLoad(builder, mangled);
                KRT_IRGEN_FREE(mangled);
                return v;
            }
            KRT_IRGEN_FREE(mangled);
        }
    }
    if (expr->is_function_reference && expr->resolved_type.function) {
        return irgen_function_value(builder, expr);
    }
    return KrtIrLoad(builder, KrtIrVarTypeResolveIRName(builder, var_name));
}
static KrtIRValue irgen_expr_number(KrtIRBuilder* builder, ASTNode* expr) {
    if (expr->is_integer_literal) {
        return KrtIrInteger(expr->integer_value, krt_ir_infer_mangle_type(builder, expr));
    }
    KrtIRValue result = KrtIrImmF(builder, expr->data.number_value);
    if (expr->declared_type.token == TOKEN_FLOAT32) {
        result.value_type = TOKEN_FLOAT32;
    }
    return result;
}
static KrtIRValue irgen_expr_boolean(KrtIRBuilder* builder, ASTNode* expr) {
    return KrtIrImm(builder, expr->data.boolean_value ? 1 : 0);
}
static KrtIRValue irgen_expr_string(KrtIRBuilder* builder, ASTNode* expr) {
    return KrtIrStringConst(builder, expr->data.string_value);
}
static KrtIRValue irgen_expr_char_literal(KrtIRBuilder* builder, ASTNode* expr) {
    return KrtIrImm(builder, (double)(unsigned char)expr->data.char_value);
}
static KrtIRValue irgen_typed_call_argument(KrtIRBuilder* builder, ASTNode* call, int index);
static ASTNode* irgen_find_constructor_decl(KrtIRBuilder* builder, const char* class_name, int arg_count) {
    int layout_index = KrtIrLayoutFindIndex(builder, class_name);
    if (layout_index < 0 || !builder->layouts[layout_index].declaration) {
        return NULL;
    }
    ASTNode* body = builder->layouts[layout_index].declaration->data.class_decl.body;
    if (!body) {
        return NULL;
    }
    int member_count = body->type == AST_BLOCK ? body->data.block.statement_count : 1;
    for (int i = 0; i < member_count; i++) {
        ASTNode* member = body->type == AST_BLOCK ? body->data.block.statements[i] : body;
        if (member && member->type == AST_ACCESS_MODIFIER) {
            member = member->data.access_modifier.member;
        }
        if (!member) {
            continue;
        }
        if (member->type == AST_FUNCTION_DECLARATION && member->data.function_decl.name &&
            !strcmp(member->data.function_decl.name, class_name) &&
            member->data.function_decl.parameter_count == arg_count) {
            return member;
        }
    }
    return NULL;
}
static void irgen_emit_field_initializers(KrtIRBuilder* builder, const char* class_name, KrtIRValue object) {
    int index = KrtIrLayoutFindIndex(builder, class_name);
    if (index < 0) {
        return;
    }
    KrtIRClassLayout* layout = &builder->layouts[index];
    if (layout->base_index >= 0) {
        irgen_emit_field_initializers(builder, builder->layouts[layout->base_index].class_name, object);
    }
    const ASTNode* body = layout->declaration ? layout->declaration->data.class_decl.body : NULL;
    if (!body || body->type != AST_BLOCK) {
        return;
    }
    bool saved_active = g_field_init_active;
    KrtIRValue saved_this = g_field_init_this;
    g_field_init_active = true;
    g_field_init_this = object;
    krt_ir_push_class_context(builder, class_name);
    for (int i = 0; i < body->data.block.statement_count; i++) {
        ASTNode* member = body->data.block.statements[i];
        if (member && member->type == AST_ACCESS_MODIFIER) {
            member = member->data.access_modifier.member;
        }
        if (!member || member->type != AST_VARIABLE_DECLARATION || !member->data.variable_decl.value ||
            !member->data.variable_decl.name) {
            continue;
        }
        KrtSourceType field_type = irgen_decl_source_type(member);
        KrtIRValue value = irgen_value_for_source_type(builder, member->data.variable_decl.value, field_type);
        irgen_store_field(builder, object, class_name, member->data.variable_decl.name, value);
    }
    krt_ir_pop_class_context(builder);
    g_field_init_active = saved_active;
    g_field_init_this = saved_this;
}
static KrtIRValue irgen_expr_new_expression(KrtIRBuilder* builder, ASTNode* expr) {
    const char* class_name = expr->data.new_expr.class_name;
    int layout_size = KrtIrLayoutGetSize(builder, class_name);
    if (KrtIrLayoutIsStruct(builder, class_name) && layout_size <= 0) {
        layout_size = 1;
    }
    double alloc_size = (double)layout_size;
    KrtIRValue obj = irgen_allocate_memory(builder, KrtIrImm(builder, alloc_size));
    KrtIRBasicBlock* guard_end = KrtIrAllocGuardStart(builder, obj, "new");
    if (class_name) {
        KrtIrStorePtrSized(builder, obj, -KRT_IRGEN_HEAP_HEADER_SIZE,
                           KrtIrInteger(irgen_class_tag(class_name), TOKEN_INT64), 8);
        if (KrtIrLayoutIsStruct(builder, class_name)) {
            irgen_init_struct_fields(builder, obj, class_name, 0);
        }
    }
    irgen_emit_field_initializers(builder, class_name, obj);
    int ac = expr->data.new_expr.argument_count;
    char* ctor_name = name_mangle_constructor(class_name, ac);
    if (ctor_name) {
        bool exists = false;
        KrtIRFunction* f = builder->module->functions;
        while (f) {
            if (strcmp(f->name, ctor_name) == 0) {
                exists = true;
                break;
            }
            f = f->next;
        }
        if (!exists) {
            ASTNode* ctor_decl = irgen_find_constructor_decl(builder, class_name, ac);
            if (!ctor_decl && expr->function_type && expr->function_type->parameter_count == ac) {
                exists = true;
            } else if (ctor_decl) {
                KrtIRParam* decl_params = (KrtIRParam*)KRT_CALLOC((size_t)ac + 1, sizeof(*decl_params));
                if (!decl_params) {
                    KRT_IRGEN_FREE(ctor_name);
                    KRT_COMPILE_ERROR("Unable to allocate constructor declaration parameters");
                }
                decl_params[0].name = "this";
                decl_params[0].type = TOKEN_UINT64;
                for (int i = 0; i < ac; i++) {
                    decl_params[i + 1].name = ctor_decl->data.function_decl.parameters[i];
                    decl_params[i + 1].type = ctor_decl->function_type
                                                  ? KrtSourceAbiStorage(ctor_decl->function_type->parameters[i])
                                                  : (ctor_decl->data.function_decl.parameter_types
                                                         ? ctor_decl->data.function_decl.parameter_types[i]
                                                         : TOKEN_UINT64);
                    decl_params[i + 1].is_array = ctor_decl->function_type
                                                      ? ctor_decl->function_type->parameters[i].is_array_parameter
                                                      : (ctor_decl->data.function_decl.parameter_is_array &&
                                                         ctor_decl->data.function_decl.parameter_is_array[i]);
                }
                irgen_create_function(builder, ctor_name, decl_params, ac + 1, TOKEN_VOID);
                KRT_FREE(decl_params);
                exists = true;
            }
        }
        if (exists) {
            KrtIRValue* cargs = KRT_IRGEN_ALLOC_ARGS(ac + 1);
            if (!cargs) {
                KRT_IRGEN_FREE(ctor_name);
                KrtIrAllocGuardEnd(builder, guard_end);
                return obj;
            }
            KRT_IRGEN_SET_ARG(cargs, 0, obj);
            for (int i = 0; i < ac; i++) {
                ASTNode call = {.type = AST_CALL, .function_type = expr->function_type};
                call.data.call.arguments = expr->data.new_expr.arguments;
                KRT_IRGEN_SET_ARG(cargs, i + 1, irgen_typed_call_argument(builder, &call, i));
            }
            KrtIrCall(builder, ctor_name, cargs, ac + 1);
            KRT_IRGEN_FREE(cargs);
        }
        KRT_IRGEN_FREE(ctor_name);
    }
    KrtIrAllocGuardEnd(builder, guard_end);
    return obj;
}
static KrtIRValue irgen_expr_logical_operation(KrtIRBuilder* builder, ASTNode* left, ASTNode* right, bool is_or) {
    static _Thread_local int logical_id = 0;
    int id = logical_id++;
    char res_name[64];
    snprintf(res_name, sizeof(res_name), "__log_%d", id);
    KrtIRBasicBlock* rhs_block = irgen_create_blockf(builder, is_or ? "or_rhs" : "and_rhs");
    KrtIRBasicBlock* short_block = irgen_create_blockf(builder, is_or ? "or_short" : "and_short");
    KrtIRBasicBlock* end_block = irgen_create_blockf(builder, is_or ? "or_end" : "and_end");
    KrtIrAlloc(builder, res_name);
    KrtIRValue lhs = krt_ir_generate_expression(builder, left);
    if (is_or) {
        KrtIrBranch(builder, lhs, short_block, rhs_block);
    } else {
        KrtIrBranch(builder, lhs, rhs_block, short_block);
    }
    KrtIrBlockSetCurrent(builder, rhs_block);
    KrtIRValue rhs = krt_ir_generate_expression(builder, right);
    if (rhs.value_type != TOKEN_BOOL) {
        rhs = KrtIrCast(builder, rhs, TOKEN_BOOL);
    }
    KrtIrStore(builder, res_name, rhs);
    KrtIrJump(builder, end_block);
    KrtIrBlockSetCurrent(builder, short_block);
    KrtIrStore(builder, res_name, is_or ? KRT_IMM_TRUE(builder) : KRT_IMM_FALSE(builder));
    KrtIrJump(builder, end_block);
    KrtIrBlockSetCurrent(builder, end_block);
    return KrtIrLoad(builder, res_name);
}
static KrtIRValue irgen_capture(KrtIRBuilder* builder, KrtIRValue value) {
    return value.type == KRT_IR_VALUE_VAR || value.type == KRT_IR_VALUE_ARG
               ? KrtIrCast(builder, value, value.value_type)
               : value;
}
static bool irgen_may_mutate(ASTNode* expr) {
    if (!expr) {
        return false;
    }
    switch (expr->type) {
    case AST_IDENTIFIER:
    case AST_NUMBER:
    case AST_STRING:
    case AST_BOOLEAN:
    case AST_NULL:
    case AST_CHAR_LITERAL:
        return false;
    case AST_UNARY_OPERATION:
        return expr->data.unary_op.operator == TOKEN_INCREMENT || expr->data.unary_op.operator == TOKEN_DECREMENT ||
               irgen_may_mutate(expr->data.unary_op.operand);
    case AST_BINARY_OPERATION:
        return expr->data.binary_op.operator == TOKEN_ASSIGN || irgen_may_mutate(expr->data.binary_op.left) ||
               irgen_may_mutate(expr->data.binary_op.right);
    case AST_CAST_EXPRESSION:
        return irgen_may_mutate(expr->data.cast_expr.expression);
    case AST_ADDRESS_OF:
        return irgen_may_mutate(expr->data.address_of.operand);
    case AST_POINTER_DEREFERENCE:
        return irgen_may_mutate(expr->data.pointer_deref.pointer);
    default:
        return true;
    }
}
static KrtIRValue irgen_call_argument(KrtIRBuilder* builder, ASTNode* expr) {
    if (expr->is_ref_argument) {
        return irgen_capture(builder, irgen_address(builder, expr));
    }
    return irgen_capture(builder, krt_ir_generate_expression(builder, expr));
}
static KrtIRValue irgen_typed_call_argument(KrtIRBuilder* builder, ASTNode* call, int index) {
    ASTNode* argument = call->data.call.arguments[index];
    KrtIRValue value = irgen_call_argument(builder, argument);
    if (!call->function_type || index >= call->function_type->parameter_count) {
        return value;
    }
    KrtSourceType parameter = call->function_type->parameters[index];
    if (!parameter.is_ref) {
        const char* struct_name = irgen_struct_type_name(builder, parameter);
        if (struct_name) {
            return irgen_clone_struct(builder, value, struct_name);
        }
        if (irgen_type_is_interface(builder, parameter)) {
            const char* source_struct = irgen_struct_type_name(builder, argument->resolved_type);
            if (source_struct) {
                return irgen_clone_struct(builder, value, source_struct);
            }
        }
        if (parameter.token == TOKEN_OBJECT) {
            return irgen_box_for_object(builder, argument, value);
        }
    }
    bool is_array = argument->type == AST_ARRAY_LITERAL || KrtIrArrayExprElementType(builder, argument) != TOKEN_EOF;
    KrtTokenType type = KrtSourceAbiStorage(parameter);
    if (parameter.is_ref || KrtSourceIsPointer(parameter) ||
        (!is_array &&
         (KrtTokenIntegerBits(type) || irgen_is_float_token(type) || type == TOKEN_BOOL || type == TOKEN_CHAR))) {
        return irgen_cast_scalar_value(builder, value, type);
    }
    return irgen_box_if_needed(builder, type, argument, value);
}
static KrtIRValue irgen_expr_binary_operation(KrtIRBuilder* builder, ASTNode* expr) {
    if (expr->data.binary_op.operator == TOKEN_NULL_COALESCING) {
        return irgen_nullable_value(builder, expr->data.binary_op.left, expr->data.binary_op.right);
    }
    if (expr->data.binary_op.operator == TOKEN_AND || expr->data.binary_op.operator == TOKEN_OR) {
        return irgen_expr_logical_operation(builder, expr->data.binary_op.left, expr->data.binary_op.right,
                                            expr->data.binary_op.operator == TOKEN_OR);
    }
    bool floating = irgen_binop_is_float(builder, expr);
    KrtTokenType precision = TOKEN_FLOAT64;
    if (floating) {
        KrtTokenType left = expr->data.binary_op.left->resolved_type.token;
        KrtTokenType right = expr->data.binary_op.right->resolved_type.token;
        if (left != TOKEN_FLOAT64 && right != TOKEN_FLOAT64 && (left == TOKEN_FLOAT32 || right == TOKEN_FLOAT32)) {
            precision = TOKEN_FLOAT32;
        }
    }
    KrtIRValue lhs = floating ? irgen_float_operand(builder, expr->data.binary_op.left, precision)
                              : krt_ir_generate_expression(builder, expr->data.binary_op.left);
    if (irgen_may_mutate(expr->data.binary_op.right)) {
        lhs = irgen_capture(builder, lhs);
    }
    KrtIRValue rhs = floating ? irgen_float_operand(builder, expr->data.binary_op.right, precision)
                              : krt_ir_generate_expression(builder, expr->data.binary_op.right);
    bool lp = KrtSourceIsPointer(expr->data.binary_op.left->resolved_type);
    bool rp = KrtSourceIsPointer(expr->data.binary_op.right->resolved_type);
    KrtTokenType op = expr->data.binary_op.operator;
    if (lp || rp) {
        lhs = KrtIrCast(builder, lhs, TOKEN_UINT64);
        rhs = KrtIrCast(builder, rhs, TOKEN_UINT64);
        if (lp && rp && op == TOKEN_MINUS) {
            KrtIRValue distance = KrtIrSub(builder, lhs, rhs);
            /* Element difference is computed signed, then represented as usize. */
            distance = KrtIrCast(builder, distance, TOKEN_INT64);
            return KrtIrCast(
                builder,
                KrtIrDiv(builder, distance,
                         KrtIrInteger(irgen_array_element_size(builder, expr->data.binary_op.left), TOKEN_INT64)),
                TOKEN_UINT64);
        }
        if (lp != rp && (op == TOKEN_PLUS || op == TOKEN_MINUS)) {
            ASTNode* pointer = lp ? expr->data.binary_op.left : expr->data.binary_op.right;
            KrtIRValue offset = KrtIrMul(builder, lp ? rhs : lhs,
                                         KrtIrInteger(irgen_array_element_size(builder, pointer), TOKEN_UINT64));
            return op == TOKEN_PLUS ? KrtIrAdd(builder, lp ? lhs : rhs, offset) : KrtIrSub(builder, lhs, offset);
        }
    }
    switch (expr->data.binary_op.operator) {
    case TOKEN_ASSIGN: {
        rhs = irgen_convert_value_for_target(builder, expr->data.binary_op.right, rhs,
                                             expr->data.binary_op.left->resolved_type);
        if (expr->data.binary_op.left->type == AST_IDENTIFIER) {
            const char* name = expr->data.binary_op.left->data.identifier_name;
            if (expr->data.binary_op.left->is_ref_binding) {
                KrtTokenType type = irgen_ref_slot_type(builder, expr->data.binary_op.left->resolved_type);
                KrtIrStorePtrSized(builder, irgen_address(builder, expr->data.binary_op.left), 0,
                                   KrtIrCast(builder, rhs, type), KrtIrSizeFromToken(type));
                return rhs;
            }
            if (expr->data.binary_op.left->is_implicit_field) {
                KrtIRValue base = g_field_init_active ? g_field_init_this : KrtIrArg(builder, 0);
                irgen_store_field(builder, base, krt_ir_current_class_context(builder), name, rhs);
            } else {
                KrtIrStore(builder, KrtIrVarTypeResolveIRName(builder, name), rhs);
            }
            return rhs;
        }
        if (expr->data.binary_op.left->type == AST_MEMBER_ACCESS) {
            ASTNode* objexpr = expr->data.binary_op.left->data.member_access.object;
            const char* member_name = expr->data.binary_op.left->data.member_access.member_name;
            if (objexpr->type == AST_THIS || objexpr->type == AST_BASE) {
                const char* current_class = krt_ir_current_class_context(builder);
                KrtIRValue this_val = g_field_init_active ? g_field_init_this : KrtIrArg(builder, 0);
                irgen_store_field(builder, this_val, current_class, member_name, rhs);
                return rhs;
            }
            if (objexpr->type == AST_IDENTIFIER) {
                const char* owner = expr->data.binary_op.left->data.member_access.resolved_class_name;
                if (owner && KrtIrLayoutGetOffset(builder, owner, member_name) >= 0) {
                    irgen_store_field(builder, krt_ir_generate_expression(builder, objexpr), owner, member_name, rhs);
                    return rhs;
                }
                const char* class_name = objexpr->data.identifier_name;
                char* mangled = krt_ir_mangle_static_member(class_name, member_name);
                if (mangled) {
                    KrtIrStore(builder, mangled, rhs);
                    KRT_IRGEN_FREE(mangled);
                    return rhs;
                }
            }
            if (expr->data.binary_op.left->data.member_access.resolved_class_name) {
                KrtIRValue base = krt_ir_generate_expression(builder, objexpr);
                irgen_store_field(builder, base, expr->data.binary_op.left->data.member_access.resolved_class_name,
                                  member_name, rhs);
                return rhs;
            }
        }
        return rhs;
    }
    case TOKEN_PLUS: {
        bool left_is_string = irgen_is_string_expression(builder, expr->data.binary_op.left);
        bool right_is_string = irgen_is_string_expression(builder, expr->data.binary_op.right);
        if (left_is_string || right_is_string) {
            KrtIRValue string_lhs = convert_to_string_if_needed(builder, expr->data.binary_op.left, lhs);
            KrtIRValue string_rhs = convert_to_string_if_needed(builder, expr->data.binary_op.right, rhs);
            return irgen_synth_strcat(builder, string_lhs, string_rhs);
        }
        if (floating) {
            return KrtIrFloatBinary(builder, KRT_IR_FADD, lhs, rhs);
        }
        return KrtIrAdd(builder, lhs, rhs);
    }
    case TOKEN_MINUS:
        if (floating) {
            return KrtIrFloatBinary(builder, KRT_IR_FSUB, lhs, rhs);
        }
        return KrtIrSub(builder, lhs, rhs);
    case TOKEN_MULTIPLY:
        if (floating) {
            return KrtIrFloatBinary(builder, KRT_IR_FMUL, lhs, rhs);
        }
        return KrtIrMul(builder, lhs, rhs);
    case TOKEN_DIVIDE:
        if (floating) {
            return KrtIrFloatBinary(builder, KRT_IR_FDIV, lhs, rhs);
        }
        return KrtIrDiv(builder, lhs, rhs);
    case TOKEN_MODULO:
        if (floating) {
            return KrtIrFloatBinary(builder, KRT_IR_FMOD, lhs, rhs);
        }
        return KrtIrMod(builder, lhs, rhs);
    case TOKEN_BITWISE_AND:
        return KrtIrAnd(builder, lhs, rhs);
    case TOKEN_BITWISE_OR:
    case TOKEN_PIPE:
        return KrtIrOr(builder, lhs, rhs);
    case TOKEN_BITWISE_XOR:
        return KrtIrXor(builder, lhs, rhs);
    case TOKEN_LSHIFT:
        return KrtIrLshift(builder, lhs, rhs);
    case TOKEN_RSHIFT:
        return KrtIrRshift(builder, lhs, rhs);
    /* `**` is only ever a double pointer dereference in the grammar; there is
     * no binary power operator, so no POWER node is produced here. */
    case TOKEN_LESS:
        if (irgen_is_string_expression(builder, expr->data.binary_op.left) ||
            irgen_is_string_expression(builder, expr->data.binary_op.right)) {
            KRT_COMPILE_ERROR("String values do not support relational comparisons");
        }
        if (floating) {
            return KrtIrCompare(builder, KRT_IR_FLT, lhs, rhs);
        }
        return KrtIrCompare(builder, KRT_IR_LT, lhs, rhs);
    case TOKEN_GREATER:
        if (irgen_is_string_expression(builder, expr->data.binary_op.left) ||
            irgen_is_string_expression(builder, expr->data.binary_op.right)) {
            KRT_COMPILE_ERROR("String values do not support relational comparisons");
        }
        if (floating) {
            return KrtIrCompare(builder, KRT_IR_FGT, lhs, rhs);
        }
        return KrtIrCompare(builder, KRT_IR_GT, lhs, rhs);
    case TOKEN_EQUAL: {
        bool left_string = irgen_is_string_expression(builder, expr->data.binary_op.left);
        bool right_string = irgen_is_string_expression(builder, expr->data.binary_op.right);
        if (left_string && right_string) {
            return irgen_synth_streq(builder, lhs, rhs);
        }
        if (left_string || right_string) {
            ASTNode* other = left_string ? expr->data.binary_op.right : expr->data.binary_op.left;
            if (!is_null_expression(other)) {
                KRT_COMPILE_ERROR("String values only support equality comparisons with strings or null");
            }
            KrtIRValue string_value = left_string ? lhs : rhs;
            return KrtIrCompare(builder, KRT_IR_EQ, KrtIrCast(builder, string_value, TOKEN_UINT64),
                                KrtIrInteger(0, TOKEN_UINT64));
        }
        if (floating) {
            return KrtIrCompare(builder, KRT_IR_FEQ, lhs, rhs);
        }
        return KrtIrCompare(builder, KRT_IR_EQ, lhs, rhs);
    }
    case TOKEN_LESS_EQUAL:
        if (irgen_is_string_expression(builder, expr->data.binary_op.left) ||
            irgen_is_string_expression(builder, expr->data.binary_op.right)) {
            KRT_COMPILE_ERROR("String values do not support relational comparisons");
        }
        if (floating) {
            return KrtIrCompare(builder, KRT_IR_FLE, lhs, rhs);
        }
        return KrtIrCompare(builder, KRT_IR_LE, lhs, rhs);
    case TOKEN_GREATER_EQUAL:
        if (irgen_is_string_expression(builder, expr->data.binary_op.left) ||
            irgen_is_string_expression(builder, expr->data.binary_op.right)) {
            KRT_COMPILE_ERROR("String values do not support relational comparisons");
        }
        if (floating) {
            return KrtIrCompare(builder, KRT_IR_FGE, lhs, rhs);
        }
        return KrtIrCompare(builder, KRT_IR_GE, lhs, rhs);
    case TOKEN_NOT_EQUAL: {
        bool left_string = irgen_is_string_expression(builder, expr->data.binary_op.left);
        bool right_string = irgen_is_string_expression(builder, expr->data.binary_op.right);
        if (left_string && right_string) {
            KrtIRValue eq = irgen_synth_streq(builder, lhs, rhs);
            return KrtIrCompare(builder, KRT_IR_EQ, eq, KRT_IMM_ZERO(builder));
        }
        if (left_string || right_string) {
            ASTNode* other = left_string ? expr->data.binary_op.right : expr->data.binary_op.left;
            if (!is_null_expression(other)) {
                KRT_COMPILE_ERROR("String values only support equality comparisons with strings or null");
            }
            KrtIRValue string_value = left_string ? lhs : rhs;
            return KrtIrCompare(builder, KRT_IR_NE, KrtIrCast(builder, string_value, TOKEN_UINT64),
                                KrtIrInteger(0, TOKEN_UINT64));
        }
        if (floating) {
            return KrtIrCompare(builder, KRT_IR_FNE, lhs, rhs);
        }
        return KrtIrCompare(builder, KRT_IR_NE, lhs, rhs);
    }
    default:
        return lhs;
    }
}
static KrtIRValue irgen_expr_unary_operation(KrtIRBuilder* builder, ASTNode* expr) {
    ASTNode* target = expr->data.unary_op.operand;
    bool memory_update =
        (expr->data.unary_op.operator == TOKEN_INCREMENT || expr->data.unary_op.operator == TOKEN_DECREMENT) &&
        (target->type == AST_POINTER_DEREFERENCE || target->type == AST_ARRAY_ACCESS ||
         target->type == AST_MEMBER_ACCESS || target->is_implicit_field || target->is_ref_binding);
    KrtIRValue address = {0};
    KrtIRValue operand;
    if (memory_update) {
        address = KrtIrCast(builder, irgen_address(builder, target), TOKEN_UINT64);
        KrtTokenType type = KrtSourceStorage(target->resolved_type);
        operand = KrtIrTyped(builder, KrtIrLoadPtrSized(builder, address, 0, KrtIrSizeFromToken(type)), type);
    } else {
        operand = krt_ir_generate_expression(builder, target);
    }
    switch (expr->data.unary_op.operator) {
    case TOKEN_INCREMENT:
    case TOKEN_DECREMENT: {
        KrtIRValue previous = KrtIrCast(builder, operand, operand.value_type);
        KrtIRValue step =
            KrtIrInteger(KrtSourceIsPointer(target->resolved_type) ? irgen_array_element_size(builder, target) : 1,
                         operand.value_type);
        KrtIRValue next;
        if (irgen_is_float_token(operand.value_type)) {
            next =
                KrtIrFloatBinary(builder, expr->data.unary_op.operator == TOKEN_INCREMENT ? KRT_IR_FADD : KRT_IR_FSUB,
                                 previous, KrtIrImmF(builder, 1.0));
        } else {
            next = expr->data.unary_op.operator == TOKEN_INCREMENT ? KrtIrAdd(builder, previous, step)
                                                                   : KrtIrSub(builder, previous, step);
        }
        next = KrtIrCast(builder, next, operand.value_type);
        if (memory_update) {
            KrtIrStorePtrSized(builder, address, 0, next, KrtIrSizeFromToken(operand.value_type));
        } else {
            KrtIrStore(builder, KrtIrVarTypeResolveIRName(builder, target->data.identifier_name), next);
        }
        return expr->data.unary_op.is_postfix ? previous : next;
    }
    case TOKEN_MINUS:
        if (operand.type == KRT_IR_VALUE_INTEGER) {
            KrtTokenType type = operand.value_type;
            if (operand.data.integer == ((KrtUInt128)1 << 127)) {
                type = TOKEN_INT128;
            }
            return KrtIrInteger(-operand.data.integer, type);
        }
        if (irgen_is_float_token(operand.value_type)) {
            /* Subtract from negative zero so negating +0.0 preserves its sign change. */
            KrtIRValue zero = KrtIrImmF(builder, -0.0);
            zero.value_type = operand.value_type;
            return KrtIrFloatBinary(builder, KRT_IR_FSUB, zero, operand);
        }
        return KrtIrSub(builder, KRT_IMM_ZERO(builder), operand);
    case TOKEN_TILDE:
        return KrtIrXor(builder, operand, KrtIrInteger(~(KrtUInt128)0, operand.value_type));
    case TOKEN_NOT:
        if (irgen_is_float_token(operand.value_type)) {
            return KrtIrCompare(builder, KRT_IR_FEQ, operand, KrtIrImmF(builder, 0.0));
        }
        return KrtIrCompare(builder, KRT_IR_EQ, operand, KRT_IMM_ZERO(builder));
    default:
        return operand;
    }
}
static KrtIRValue irgen_static_method_value(KrtIRBuilder* builder, const char* owner, const char* member_name,
                                            KrtFunctionType* signature) {
    KrtTokenType* types = KrtIrArenaAlloc(builder->arena, (size_t)(signature->parameter_count + 1) * sizeof(*types));
    KRT_IRGEN_CHECK_ALLOC(types, void_val_return());
    for (int i = 0; i < signature->parameter_count; i++) {
        types[i] = KrtSourceStorage(signature->parameters[i]);
    }
    const char* ns_path[2] = {owner, NULL};
    char* mangled = name_mangle_function(ns_path, member_name, types, signature->parameter_count);
    KRT_IRGEN_CHECK_ALLOC(mangled, void_val_return());
    KrtIRValue value = {.type = KRT_IR_VALUE_FUNCTION, .value_type = TOKEN_UINT64};
    value.data.function_name = KrtIrArenaStrdup(builder->arena, mangled);
    KRT_FREE(mangled);
    KRT_IRGEN_CHECK_ALLOC(value.data.function_name, void_val_return());
    return value;
}
static KrtIRValue irgen_expr_member_access(KrtIRBuilder* builder, ASTNode* expr) {
    if (expr->data.member_access.resolved_builtin_member == KRT_BUILTIN_MEMBER_STRING_LENGTH) {
        KrtIRValue string = krt_ir_generate_expression(builder, expr->data.member_access.object);
        return KrtIrTyped(builder, KrtIrSynthStrlen(builder, string), TOKEN_INT32);
    }
    if (expr->data.member_access.resolved_builtin_member == KRT_BUILTIN_MEMBER_ARRAY_LENGTH) {
        ASTNode* object = expr->data.member_access.object;
        bool managed = KrtIrArrayExprIsManaged(builder, object);
        KrtIRValue array = krt_ir_generate_expression(builder, object);
        if (!managed) {
            return KrtIrTyped(builder, KrtIrImm(builder, 0), TOKEN_INT32);
        }
        char slot[64], present_label[64], end_label[64];
        int id = builder->label_counter++;
        snprintf(slot, sizeof(slot), "__alen_%d", id);
        snprintf(present_label, sizeof(present_label), "array_len_present_%d", id);
        snprintf(end_label, sizeof(end_label), "array_len_end_%d", id);
        KrtIRBasicBlock* present = irgen_create_block(builder, present_label);
        KrtIRBasicBlock* end = irgen_create_block(builder, end_label);
        KrtIrAlloc(builder, slot);
        KrtIrStore(builder, slot, KrtIrImm(builder, 0));
        KrtIrBranch(builder, KrtIrCompare(builder, KRT_IR_NE, array, KRT_IMM_ZERO(builder)), present, end);
        KrtIrBlockSetCurrent(builder, present);
        KrtIRValue length = KrtIrLoadPtr(builder, array, -KRT_IRGEN_HEAP_HEADER_SIZE);
        KrtIrStore(builder, slot, KrtIrCast(builder, length, TOKEN_INT32));
        KrtIrJump(builder, end);
        KrtIrBlockSetCurrent(builder, end);
        return KrtIrTyped(builder, KrtIrLoad(builder, slot), TOKEN_INT32);
    }
    if (expr->data.member_access.object && expr->data.member_access.object->type == AST_IDENTIFIER) {
        const char* class_name = expr->data.member_access.object->data.identifier_name;
        const char* member_name = expr->data.member_access.member_name;
        const char* mangled_name = expr->data.member_access.resolved_mangled_name;
        if (mangled_name) {
            KrtIRGlobal* global = KrtIrModuleFindGlobal(builder->module, mangled_name);
            if (global) {
                return KrtIrLoad(builder, mangled_name);
            }
        }
        if (!expr->data.member_access.resolved_class_name) {
            char* flat = krt_ir_mangle_static_member(class_name, member_name);
            if (flat) {
                KrtIRValue value = KrtIrLoad(builder, flat);
                KRT_IRGEN_FREE(flat);
                return value;
            }
        }
        char* fallback_mangled = krt_ir_mangle_static_member(class_name, member_name);
        if (fallback_mangled) {
            KrtIRGlobal* global = KrtIrModuleFindGlobal(builder->module, fallback_mangled);
            if (global) {
                KrtIRValue value = KrtIrLoad(builder, fallback_mangled);
                KRT_IRGEN_FREE(fallback_mangled);
                return value;
            }
            KRT_IRGEN_FREE(fallback_mangled);
        }
    }
    if (expr->resolved_type.function && expr->data.member_access.resolved_class_name) {
        return irgen_function_value(builder, expr);
    }
    if (expr->data.member_access.object && expr->data.member_access.object->type == AST_THIS) {
        const char* current_class = krt_ir_current_class_context(builder);
        const char* field_name = expr->data.member_access.member_name;
        KrtIRValue this_val = g_field_init_active ? g_field_init_this : KrtIrArg(builder, 0);
        return irgen_load_field(builder, this_val, current_class, field_name);
    }
    if (expr->data.member_access.resolved_class_name) {
        const char* field_name = expr->data.member_access.member_name;
        KrtIRValue base = krt_ir_generate_expression(builder, expr->data.member_access.object);
        return irgen_load_field(builder, base, expr->data.member_access.resolved_class_name, field_name);
    }
    return void_val_return();
}
static KrtIRValue irgen_expr_call(KrtIRBuilder* builder, ASTNode* expr) {
    if (expr->is_indirect_call) {
        ASTNode callee = {.type = AST_IDENTIFIER};
        callee.data.identifier_name = expr->data.call.name;
        KrtIRValue closure = expr->data.call.object ? krt_ir_generate_expression(builder, expr->data.call.object)
                                                    : irgen_expr_identifier(builder, &callee);
        closure = irgen_capture(builder, closure);
        /* The closure pointer is the hidden environment argument; the code
         * pointer lives in its first word. */
        KrtIRValue code = KrtIrLoadPtrSized(builder, closure, 0, KRT_IRGEN_POINTER_SIZE);
        int count = expr->data.call.argument_count;
        KrtIRValue* args = KrtIrArenaAlloc(builder->arena, (size_t)(count + 1) * sizeof(*args));
        KRT_IRGEN_CHECK_ALLOC(args, void_val_return());
        for (int i = 0; i < count; i++) {
            args[i] = irgen_typed_call_argument(builder, expr, i);
        }
        args[count] = closure;
        return KrtIrCallIndirect(builder, code, args, count + 1, expr->function_type);
    }
    const char* func_name = expr->data.call.name;
    if (expr->data.call.object && !expr->data.call.is_instance_call && expr->data.call.object->type != AST_IDENTIFIER) {
        krt_ir_generate_expression(builder, expr->data.call.object);
    }
    if (!expr->data.call.object && strcmp(func_name, "KrtMalloc") == 0 && expr->data.call.argument_count == 1) {
        KrtIRValue size = krt_ir_generate_expression(builder, expr->data.call.arguments[0]);
        return irgen_allocate_memory(builder, size);
    }
    if (!expr->data.call.object && strcmp(func_name, "KrtFree") == 0 && expr->data.call.argument_count == 1) {
        KrtIRValue ptr = krt_ir_generate_expression(builder, expr->data.call.arguments[0]);
        irgen_free_memory(builder, ptr);
        return void_val_return();
    }
    if (expr->data.call.object || expr->data.call.is_instance_call) {
        if (expr->data.call.is_instance_call || expr->data.call.object->type == AST_IDENTIFIER) {
            const char* class_name = expr->data.call.is_instance_call ? expr->data.call.resolved_class_name
                                                                      : expr->data.call.object->data.identifier_name;
            char* fallback_mangled = NULL;
            const char* call_func_name = expr->data.call.resolved_mangled_name;
            if (!call_func_name) {
                const char* ns_path[2] = {class_name, NULL};
                fallback_mangled = krt_ir_mangle_call_function_name(
                    builder, ns_path, func_name, expr->data.call.arguments, expr->data.call.argument_count);
                call_func_name = fallback_mangled ? fallback_mangled : func_name;
            }
            if (expr->data.call.is_instance_call) {
                KrtIRValue this_val = expr->data.call.object
                                          ? krt_ir_generate_expression(builder, expr->data.call.object)
                                          : (g_field_init_active ? g_field_init_this : KrtIrArg(builder, 0));
                int ac = expr->data.call.argument_count;
                KrtIRValue* iargs = KRT_IRGEN_ALLOC_ARGS(ac + 1);
                KRT_IRGEN_CHECK_ALLOC(iargs, (KRT_FREE(fallback_mangled), void_val_return()));
                KRT_IRGEN_SET_ARG(iargs, 0, this_val);
                for (int i = 0; i < ac; i++) {
                    KRT_IRGEN_SET_ARG(iargs, i + 1, irgen_typed_call_argument(builder, expr, i));
                }
                KrtIRValue dispatched = {0};
                const char* owner_class =
                    expr->data.call.resolved_class_name ? expr->data.call.resolved_class_name : class_name;
                /* 'base.M()' must call the base implementation directly; entering
                 * virtual dispatch here would re-enter the override we came from. */
                bool base_receiver = expr->data.call.object && expr->data.call.object->type == AST_BASE;
                if (!base_receiver &&
                    irgen_emit_virtual_dispatch(builder, owner_class, func_name, call_func_name, iargs, ac,
                                                &dispatched)) {
                    if (expr->function_type) {
                        dispatched = KrtIrTyped(builder, dispatched, KrtIrResultStorageType(expr->function_type));
                    }
                    KRT_IRGEN_SAFE_FREE(iargs);
                    KRT_IRGEN_SAFE_FREE(fallback_mangled);
                    return dispatched;
                }
                KrtIRValue iresult = KrtIrCall(builder, call_func_name, iargs, ac + 1);
                if (expr->function_type) {
                    iresult = KrtIrTyped(builder, iresult, KrtIrResultStorageType(expr->function_type));
                }
                KRT_IRGEN_SAFE_FREE(iargs);
                KRT_IRGEN_SAFE_FREE(fallback_mangled);
                return iresult;
            }
            KrtIRValue* args = NULL;
            if (expr->data.call.argument_count > 0) {
                args = KRT_IRGEN_ALLOC_ARGS(expr->data.call.argument_count);
                KRT_IRGEN_CHECK_ALLOC(args, (KRT_FREE(fallback_mangled), void_val_return()));
                for (int i = 0; i < expr->data.call.argument_count; i++) {
                    KRT_IRGEN_SET_ARG(args, i, irgen_typed_call_argument(builder, expr, i));
                }
            }
            KrtIRValue result = {0};
            if (irgen_is_syscall_method(class_name, func_name) && expr->data.call.argument_count > 0) {
                result = KrtIrSyscall(builder, args[0], args + 1, expr->data.call.argument_count - 1);
            } else {
                result = KrtIrCall(builder, call_func_name, args, expr->data.call.argument_count);
            }
            KRT_IRGEN_SAFE_FREE(args);
            KRT_IRGEN_SAFE_FREE(fallback_mangled);
            return result;
        }
    }
    char* call_mangled = NULL;
    const char* call_func_name = !expr->data.call.resolved_class_name && irgen_is_entry_name(func_name)
                                     ? func_name
                                     : expr->data.call.resolved_mangled_name;
    if (!call_func_name) {
        KrtTokenType* param_types = NULL;
        int arg_count = expr->data.call.argument_count;
        if (arg_count > 0) {
            param_types = (KrtTokenType*)KRT_MALLOC(arg_count * sizeof(KrtTokenType));
            if (!param_types) {
                KRT_COMPILE_ERROR("Unable to allocate parameter types for '%s'", func_name);
            }
            krt_ir_fill_param_types_for_mangle(builder, expr->data.call.arguments, arg_count, param_types);
            if (expr->function_type && expr->function_type->parameter_count == arg_count) {
                for (int i = 0; i < arg_count; i++) {
                    param_types[i] = KrtSourceStorage(expr->function_type->parameters[i]);
                }
            }
        }
        const char** ns_path = krt_ir_get_namespace_path(builder, NULL);
        call_mangled = name_mangle_function(ns_path, func_name, param_types, arg_count);
        KRT_FREE(ns_path);
        if (param_types) {
            KRT_FREE(param_types);
        }
        call_func_name = call_mangled ? call_mangled : func_name;
    }
    KrtIRValue* args = NULL;
    if (expr->data.call.argument_count > 0) {
        args = KRT_IRGEN_ALLOC_ARGS(expr->data.call.argument_count);
        KRT_IRGEN_CHECK_ALLOC(args, (KRT_FREE(call_mangled), void_val_return()));
        for (int i = 0; i < expr->data.call.argument_count; i++) {
            KRT_IRGEN_SET_ARG(args, i, irgen_typed_call_argument(builder, expr, i));
        }
    }
    KrtIRValue result = {0};
    if (strcmp(func_name, "syscall") == 0 && expr->data.call.argument_count > 0) {
        result = KrtIrSyscall(builder, args[0], args + 1, expr->data.call.argument_count - 1);
    } else if (!strcmp(func_name, "__krt_platform_write") && expr->data.call.argument_count == 3) {
        result = KrtIrSyscall(builder, KrtIrImm(builder, 1), args, 3);
    } else if (!strcmp(func_name, "__krt_platform_map") && expr->data.call.argument_count == 1) {
        KrtIRValue map_args[] = {KrtIrImm(builder, 0),
                                 args[0],
                                 KrtIrImm(builder, KRT_IRGEN_MMAP_SHARED),
                                 KrtIrImm(builder, KRT_IRGEN_MMAP_ANONYMOUS),
                                 KrtIrImm(builder, -1),
                                 KrtIrImm(builder, 0)};
        KrtIRValue address = KrtIrSyscall(builder, KrtIrImm(builder, KRT_IRGEN_SYSCALL_MMAP), map_args, 6);
        /* The platform API uses null for all mmap failures. */
        result = KrtIrMul(builder, address, KrtIrCompare(builder, KRT_IR_GE, address, KrtIrImm(builder, 0)));
    } else if (!strcmp(func_name, "__krt_platform_unmap") && expr->data.call.argument_count == 2) {
        result = KrtIrSyscall(builder, KrtIrImm(builder, KRT_IRGEN_SYSCALL_MUNMAP), args, 2);
    } else if (!strcmp(func_name, "__krt_platform_exit") && expr->data.call.argument_count == 1) {
        result = KrtIrSyscall(builder, KrtIrImm(builder, KRT_IRGEN_SYSCALL_EXIT), args, 1);
    } else {
        result = KrtIrCall(builder, call_func_name, args, expr->data.call.argument_count);
        if (expr->function_type) {
            result = KrtIrTyped(builder, result, KrtIrResultStorageType(expr->function_type));
        }
    }
    KRT_IRGEN_SAFE_FREE(args);
    KRT_IRGEN_SAFE_FREE(call_mangled);
    return result;
}
static KrtIRValue irgen_expr_ternary_operation(KrtIRBuilder* builder, ASTNode* expr) {
    KrtIRValue cond = krt_ir_generate_expression(builder, expr->data.ternary_op.condition);
    KrtIRBasicBlock* true_block = irgen_create_blockf(builder, "ternary_true");
    KrtIRBasicBlock* false_block = irgen_create_blockf(builder, "ternary_false");
    KrtIRBasicBlock* end_block = irgen_create_blockf(builder, "ternary_end");
    KrtIrBranch(builder, cond, true_block, false_block);
    char res_name[64];
    snprintf(res_name, sizeof(res_name), "__ter_%d", builder->label_counter++);
    KrtIrAlloc(builder, res_name);
    bool is_address = KrtSourceIsPointer(expr->resolved_type) || KrtIrArrayExprElementType(builder, expr) != TOKEN_EOF;
    KrtTokenType result_type = is_address ? TOKEN_UINT64 : krt_ir_infer_mangle_type(builder, expr);
    KrtIrVarTypePush(builder, res_name, result_type, 0);
    KrtIrBlockSetCurrent(builder, true_block);
    KrtIRValue true_value = krt_ir_generate_expression(builder, expr->data.ternary_op.true_value);
    KrtIrStore(builder, res_name, KrtIrCast(builder, true_value, result_type));
    KrtIrJump(builder, end_block);
    KrtIrBlockSetCurrent(builder, false_block);
    KrtIRValue false_value = krt_ir_generate_expression(builder, expr->data.ternary_op.false_value);
    KrtIrStore(builder, res_name, KrtIrCast(builder, false_value, result_type));
    KrtIrJump(builder, end_block);
    KrtIrBlockSetCurrent(builder, end_block);
    return KrtIrLoad(builder, res_name);
}
static KrtIRValue irgen_typed_array_literal(KrtIRBuilder* builder, ASTNode* expr, KrtTokenType element_type) {
    int element_count = expr->data.array_literal.element_count;
    if (element_count == 0) {
        return irgen_mark_array_length(builder, irgen_allocate_memory(builder, KRT_IMM_ZERO(builder)),
                                       KrtIrImm(builder, 0));
    }
    /* Match the declaration path: the stride comes from the element type, not
     * from a hard-coded pointer width.  Reads through irgen_expr_array_access
     * use the same element size, so both sides must agree. */
    int element_size = KrtIrSizeFromToken(element_type);
    if (element_size <= 0) {
        element_size = 8;
    }
    KrtIRValue total_size = KrtIrMul(builder, KrtIrImm(builder, element_count), KrtIrImm(builder, element_size));
    KrtIRValue array_ptr = irgen_allocate_memory(builder, total_size);
    KrtIRBasicBlock* guard_end = KrtIrAllocGuardStart(builder, array_ptr, "array_literal");
    const char* struct_name = irgen_struct_type_name(builder, expr->resolved_type);
    if (!struct_name && expr->data.array_literal.elements && expr->data.array_literal.elements[0]) {
        struct_name = irgen_struct_type_name(builder, expr->data.array_literal.elements[0]->resolved_type);
    }
    for (int i = 0; i < element_count; i++) {
        KrtIRValue elem_val;
        if (struct_name) {
            KrtIRValue raw = krt_ir_generate_expression(builder, expr->data.array_literal.elements[i]);
            elem_val = irgen_clone_struct(builder, raw, struct_name);
        } else {
            elem_val = irgen_value_for_type(builder, expr->data.array_literal.elements[i], element_type);
        }
        KrtIrArrayStoreSized(builder, array_ptr, KrtIrImm(builder, i), elem_val, element_size);
    }
    KrtIrAllocGuardEnd(builder, guard_end);
    return irgen_mark_array_length(builder, array_ptr, KrtIrImm(builder, element_count));
}
static KrtIRValue irgen_expr_array_literal(KrtIRBuilder* builder, ASTNode* expr) {
    return irgen_typed_array_literal(builder, expr, irgen_array_element_type(builder, expr));
}
static KrtIRValue irgen_expr_array_access(KrtIRBuilder* builder, ASTNode* expr) {
    int element_size = irgen_array_element_size(builder, expr->data.array_access.array);
    ASTNode* array_expr = expr->data.array_access.array;
    ASTNode* index_expr = expr->data.array_access.index;
    KrtIRValue base = KrtIrCast(builder, krt_ir_generate_expression(builder, array_expr), TOKEN_UINT64);
    KrtIRValue index = krt_ir_generate_expression(builder, index_expr);
    index = KrtIrCheckedArrayIndex(builder, base, index, array_expr, index_expr);
    KrtIRValue offset = index;
    if (element_size != 1) {
        offset = KrtIrMul(builder, index, KrtIrInteger(element_size, TOKEN_UINT64));
    }
    base.value_type = TOKEN_UINT64;
    offset = KrtIrCast(builder, offset, TOKEN_UINT64);
    KrtIRValue address = KrtIrAdd(builder, base, offset);
    KrtTokenType element_type = irgen_array_element_type(builder, expr->data.array_access.array);
    if (!KrtTokenIntegerBits(element_type) && !irgen_is_float_token(element_type) && element_type != TOKEN_BOOL &&
        element_type != TOKEN_CHAR) {
        /* Class and string array elements are full-width references. */
        element_type = TOKEN_UINT64;
    }
    return KrtIrTyped(builder, KrtIrLoadPtrSized(builder, address, 0, element_size), element_type);
}
static KrtIRValue irgen_expr_lambda_expression(KrtIRBuilder* builder, ASTNode* expr) {
    char name[64];
    snprintf(name, sizeof(name), "__lambda_%d", builder->label_counter++);
    int count = expr->data.lambda_expr.parameter_count;
    int capture_count = expr->data.lambda_expr.capture_count;
    KrtIRParam* params = KRT_CALLOC((size_t)count + 1, sizeof(*params));
    KRT_IRGEN_CHECK_ALLOC(params, void_val_return());
    for (int i = 0; i < count; i++) {
        params[i].name = expr->data.lambda_expr.parameters[i];
        params[i].type = KrtSourceAbiStorage(expr->data.lambda_expr.parameter_types[i]);
        params[i].is_array = expr->data.lambda_expr.parameter_types[i].is_array_parameter;
    }
    params[count].name = "__krt_env";
    params[count].type = TOKEN_UINT64;
    KrtTokenType result = KrtIrResultStorageType(expr->resolved_type.function);
    KrtIRFunction* function = irgen_create_function(builder, name, params, count + 1, result);
    KRT_FREE(params);
    KrtIRFunction* saved_func = builder->current_function;
    KrtIRBasicBlock* saved_block = builder->current_block;
    ASTNode* saved_lambda = builder->current_lambda;
    int saved_vars = builder->var_type_count;
    builder->current_lambda = expr;
    irgen_set_function_entry(builder, function);
    for (int i = 0; i < count; i++) {
        KrtTokenType ptype = KrtSourceStorage(expr->data.lambda_expr.parameter_types[i]);
        bool parr = expr->data.lambda_expr.parameter_types[i].is_array_parameter;
        KrtIrVarTypePushParameter(builder, expr->data.lambda_expr.parameters[i], (int)ptype, parr);
    }
    if (expr->data.lambda_expr.expression) {
        KrtIrReturn(builder, krt_ir_generate_expression(builder, expr->data.lambda_expr.expression));
    } else if (expr->data.lambda_expr.body) {
        krt_ir_generate_statement(builder, expr->data.lambda_expr.body);
        if (!krt_ir_check_has_return(expr->data.lambda_expr.body)) {
            KrtIrReturn(builder, KRT_IMM_ZERO(builder));
        }
    }
    KrtIrVarTypeTruncate(builder, saved_vars);
    builder->current_function = saved_func;
    builder->current_block = saved_block;
    builder->current_lambda = saved_lambda;
    /* Word zero is a code address, followed by the captured values in declaration order. */
    int bytes = KRT_IRGEN_POINTER_SIZE;
    for (int i = 0; i < capture_count; i++) {
        int size = irgen_capture_size(expr->data.lambda_expr.capture_types[i]);
        if (bytes > INT_MAX - size) {
            KRT_COMPILE_ERROR("Closure exceeds the supported size");
        }
        bytes += size;
    }
    KrtIRValue closure = irgen_allocate_memory(builder, KrtIrImm(builder, bytes));
    KrtIRBasicBlock* guard_end = KrtIrAllocGuardStart(builder, closure, "lambda");
    KrtIRValue address = {.type = KRT_IR_VALUE_FUNCTION, .value_type = TOKEN_UINT64};
    address.data.function_name = function->name;
    KrtIrStorePtrSized(builder, closure, 0, address, KRT_IRGEN_POINTER_SIZE);
    int offset = KRT_IRGEN_POINTER_SIZE;
    for (int i = 0; i < capture_count; i++) {
        ASTNode ref = {.type = AST_IDENTIFIER, .line = expr->line, .col = expr->col};
        ref.data.identifier_name = expr->data.lambda_expr.captures[i];
        ref.resolved_type = expr->data.lambda_expr.capture_types[i];
        ref.is_ref_binding = ref.resolved_type.is_ref;
        int size = irgen_capture_size(ref.resolved_type);
        KrtIrStorePtrSized(builder, closure, offset, irgen_expr_identifier(builder, &ref), size);
        offset += size;
    }
    KrtIrAllocGuardEnd(builder, guard_end);
    return closure;
}
static KrtIRValue irgen_expr_unsafe_call(KrtIRBuilder* builder, ASTNode* expr) {
    if (expr->data.unsafe_call.is_block) {
        krt_ir_generate_statement(builder, expr->data.unsafe_call.expression);
        return void_val_return();
    }
    return krt_ir_generate_expression(builder, expr->data.unsafe_call.expression);
}
static KrtIRValue irgen_expr_interpolated_string(KrtIRBuilder* builder, ASTNode* expr) {
    int part_count = expr->data.interpolated_string.part_count;
    int expr_count = expr->data.interpolated_string.expression_count;
    if (part_count == 0 && expr_count == 0) {
        return KrtIrStringConst(builder, "");
    }
    KrtIRValue result = (part_count > 0 && expr->data.interpolated_string.string_parts[0])
                            ? KrtIrStringConst(builder, expr->data.interpolated_string.string_parts[0])
                            : KrtIrStringConst(builder, "");
    int part_idx = (part_count > 0) ? 1 : 0, expr_idx = 0;
    while (expr_idx < expr_count || part_idx < part_count) {
        if (expr_idx < expr_count && expr->data.interpolated_string.expressions[expr_idx]) {
            ASTNode* value_expr = expr->data.interpolated_string.expressions[expr_idx];
            KrtIRValue value = krt_ir_generate_expression(builder, value_expr);
            value = convert_to_string_if_needed(builder, value_expr, value);
            result = irgen_synth_strcat(builder, result, value);
            expr_idx++;
        } else if (expr_idx < expr_count) {
            expr_idx++;
        }
        if (part_idx < part_count && expr->data.interpolated_string.string_parts[part_idx]) {
            result = irgen_synth_strcat(
                builder, result, KrtIrStringConst(builder, expr->data.interpolated_string.string_parts[part_idx]));
            part_idx++;
        } else if (part_idx < part_count) {
            part_idx++;
        }
    }
    return result;
}
static KrtIRValue irgen_expr_tuple_expression(KrtIRBuilder* builder, ASTNode* expr) {
    int count = expr->data.tuple_expr.element_count;
    KrtIRValue tuple_ptr = irgen_allocate_memory(builder, KrtIrImm(builder, count * KRT_IRGEN_POINTER_SIZE));
    KrtIRBasicBlock* guard_end = KrtIrAllocGuardStart(builder, tuple_ptr, "tuple");
    for (int i = 0; i < count; i++) {
        KrtIrStorePtrSized(builder, tuple_ptr, i * KRT_IRGEN_POINTER_SIZE,
                           krt_ir_generate_expression(builder, expr->data.tuple_expr.elements[i]), 8);
    }
    KrtIrAllocGuardEnd(builder, guard_end);
    return tuple_ptr;
}
static KrtIRValue irgen_materialize_string_array(KrtIRBuilder* builder, KrtIRValue string) {
    char kn[64], cl[64], bl[64], el[64];
    int id = builder->label_counter++;
    snprintf(kn, sizeof(kn), "__bca_%d", id);
    snprintf(cl, sizeof(cl), "bca_chk_%d", id);
    snprintf(bl, sizeof(bl), "bca_body_%d", id);
    snprintf(el, sizeof(el), "bca_end_%d", id);
    string = KrtIrCast(builder, string, TOKEN_UINT64);
    KrtIRValue length = KrtIrSynthStrlen(builder, string);
    KrtIRValue array = irgen_allocate_memory(builder, length);
    KrtIrAlloc(builder, kn);
    KrtIrStore(builder, kn, KRT_IMM_ZERO(builder));
    KrtIRBasicBlock* chk = KrtIrBlockCreate(builder, cl);
    KrtIRBasicBlock* bod = KrtIrBlockCreate(builder, bl);
    KrtIRBasicBlock* fin = KrtIrBlockCreate(builder, el);
    KrtIrJump(builder, chk);
    KrtIrBlockSetCurrent(builder, chk);
    KrtIRValue k = KrtIrLoad(builder, kn);
    KrtIrBranch(builder, KrtIrCompare(builder, KRT_IR_LT, k, length), bod, fin);
    KrtIrBlockSetCurrent(builder, bod);
    KrtIRValue byte = KrtIrLoadPtrSized(builder, KrtIrAdd(builder, string, k), 0, 1);
    KrtIrArrayStoreSized(builder, array, k, byte, 1);
    KrtIrStore(builder, kn, KrtIrAdd(builder, k, KrtIrImm(builder, 1)));
    KrtIrJump(builder, chk);
    KrtIrBlockSetCurrent(builder, fin);
    return irgen_mark_array_length(builder, array, length);
}
/* Unboxing: a cast from object to a scalar checks the box tag and loads the
 * payload; a mismatched box yields zero. */
static KrtIRValue irgen_expr_cast_expression(KrtIRBuilder* builder, ASTNode* expr) {
    KrtIRValue val = krt_ir_generate_expression(builder, expr->data.cast_expr.expression);
    if (!expr->data.cast_expr.target_is_pointer &&
        expr->data.cast_expr.expression->resolved_type.token == TOKEN_OBJECT) {
        return irgen_checked_cast_local(builder, val, expr->declared_type, false, NULL);
    }
    if (expr->data.cast_expr.target_is_pointer) {
        if (KrtIrCastMaterializesArray(builder, expr)) {
            return irgen_materialize_string_array(builder, val);
        }
        if (expr->data.cast_expr.expression->resolved_type.token == TOKEN_OBJECT &&
            expr->declared_type.pointer_depth == 0) {
            KrtSourceType array_target = expr->declared_type;
            array_target.is_array = true;
            return irgen_checked_cast_local(builder, val, array_target, false, NULL);
        }
        return KrtIrCast(builder, val, TOKEN_UINT64);
    }
    if (expr->data.cast_expr.target_type == TOKEN_OBJECT) {
        return irgen_box_for_object(builder, expr->data.cast_expr.expression, val);
    }
    return KrtIrCast(builder, val, expr->data.cast_expr.target_type);
}
static KrtIRValue irgen_address(KrtIRBuilder* builder, ASTNode* operand) {
    if (operand->type == AST_POINTER_DEREFERENCE) {
        return krt_ir_generate_expression(builder, operand->data.pointer_deref.pointer);
    }
    if (operand->type == AST_ARRAY_ACCESS) {
        ASTNode* array_expr = operand->data.array_access.array;
        ASTNode* index_expr = operand->data.array_access.index;
        KrtIRValue base = KrtIrCast(builder, krt_ir_generate_expression(builder, array_expr), TOKEN_UINT64);
        KrtIRValue index = krt_ir_generate_expression(builder, index_expr);
        index = KrtIrCheckedArrayIndex(builder, base, index, array_expr, index_expr);
        return KrtIrAdd(
            builder, KrtIrCast(builder, base, TOKEN_UINT64),
            KrtIrMul(builder, index,
                     KrtIrInteger(irgen_array_element_size(builder, operand->data.array_access.array), TOKEN_UINT64)));
    }
    if (operand->type == AST_MEMBER_ACCESS) {
        ASTNode* object = operand->data.member_access.object;
        const char* member_name = operand->data.member_access.member_name;
        const char* class_name = operand->data.member_access.resolved_class_name;
        const char* mangled_name = operand->data.member_access.resolved_mangled_name;
        if (object && object->type == AST_IDENTIFIER) {
            const char* owner_name = object->data.identifier_name;
            if (mangled_name) {
                KrtIRGlobal* global = KrtIrModuleFindGlobal(builder->module, mangled_name);
                if (global) {
                    KrtIRValue storage = KrtIrVar(builder, mangled_name);
                    storage.value_type = KrtSourceStorage(operand->resolved_type);
                    return KrtIrAddressOf(builder, storage);
                }
            }
            if (!class_name) {
                char* flat = krt_ir_mangle_static_member(owner_name, member_name);
                if (flat) {
                    KrtIRValue storage = KrtIrVar(builder, flat);
                    storage.value_type = KrtSourceStorage(operand->resolved_type);
                    KrtIRValue address = KrtIrAddressOf(builder, storage);
                    KRT_IRGEN_FREE(flat);
                    return address;
                }
            }
            char* fallback = krt_ir_mangle_static_member(owner_name, member_name);
            if (fallback) {
                KrtIRGlobal* global = KrtIrModuleFindGlobal(builder->module, fallback);
                if (global) {
                    KrtIRValue storage = KrtIrVar(builder, fallback);
                    storage.value_type = KrtSourceStorage(operand->resolved_type);
                    KrtIRValue address = KrtIrAddressOf(builder, storage);
                    KRT_IRGEN_FREE(fallback);
                    return address;
                }
                KRT_IRGEN_FREE(fallback);
            }
        }
        if (operand->resolved_type.function && class_name) {
            return irgen_static_method_value(builder, class_name, member_name, operand->resolved_type.function);
        }
        if (object && (object->type == AST_THIS || object->type == AST_BASE)) {
            class_name = class_name ? class_name : krt_ir_current_class_context(builder);
            KrtIRValue base = g_field_init_active ? g_field_init_this : KrtIrArg(builder, 0);
            return irgen_field_address(builder, base, class_name, member_name);
        }
        if (class_name) {
            return irgen_field_address(builder, krt_ir_generate_expression(builder, object), class_name, member_name);
        }
        return void_val_return();
    }
    if (operand->type != AST_IDENTIFIER) {
        return void_val_return();
    }
    const char* name = operand->data.identifier_name;
    if (!name) {
        return void_val_return();
    }
    if (operand->is_implicit_field) {
        KrtIRValue base = g_field_init_active ? g_field_init_this : KrtIrArg(builder, 0);
        return irgen_field_address(builder, base, krt_ir_current_class_context(builder), name);
    }
    if (operand->is_function_reference && operand->resolved_type.function) {
        KrtFunctionType* signature = operand->resolved_type.function;
        KrtTokenType* types =
            KrtIrArenaAlloc(builder->arena, (size_t)(signature->parameter_count + 1) * sizeof(*types));
        KRT_IRGEN_CHECK_ALLOC(types, void_val_return());
        for (int i = 0; i < signature->parameter_count; i++) {
            types[i] = KrtSourceStorage(signature->parameters[i]);
        }
        const char** path = krt_ir_get_namespace_path(builder, NULL);
        char* mangled =
            irgen_is_entry_name(name) ? NULL : name_mangle_function(path, name, types, signature->parameter_count);
        KrtIRValue value = {.type = KRT_IR_VALUE_FUNCTION, .value_type = TOKEN_UINT64};
        value.data.function_name = KrtIrArenaStrdup(builder->arena, mangled ? mangled : name);
        KRT_FREE(mangled);
        KRT_FREE(path);
        KRT_IRGEN_CHECK_ALLOC(value.data.function_name, void_val_return());
        return value;
    }
    const char* local_name = KrtIrVarTypeResolveIRName(builder, name);
    if (strcmp(local_name, name)) {
        KrtIRValue storage = KrtIrVar(builder, local_name);
        storage.value_type = KrtSourceStorage(operand->resolved_type);
        return KrtIrAddressOf(builder, storage);
    }
    if (builder->current_function) {
        for (int i = 0; i < builder->current_function->param_count; i++) {
            if (!strcmp(builder->current_function->params[i].name, name)) {
                return operand->is_ref_binding ? KrtIrArg(builder, i) : KrtIrAddressOf(builder, KrtIrArg(builder, i));
            }
        }
    }
    KrtIRValue storage = KrtIrVar(builder, KrtIrVarTypeResolveIRName(builder, name));
    storage.value_type = KrtSourceStorage(operand->resolved_type);
    return KrtIrAddressOf(builder, storage);
}
static KrtIRValue irgen_expr_address_of(KrtIRBuilder* builder, ASTNode* expr) {
    ASTNode* operand = expr->data.address_of.operand;
    if (operand->is_function_reference && operand->resolved_type.function) {
        return irgen_function_value(builder, operand);
    }
    return irgen_address(builder, operand);
}
static KrtIRValue irgen_expr_stackalloc_expression(KrtIRBuilder* builder, ASTNode* expr) {
    return KrtIrStackAlloc(builder, krt_ir_generate_expression(builder, expr->data.stackalloc_expr.count_expr),
                           KrtIrSizeFromToken(KrtSourceStorage(expr->declared_type)));
}
/* All compound lvalues share the same arithmetic; their callers capture the
 * address and old value before evaluating a potentially mutating right side. */
static KrtIRValue irgen_compound_value(KrtIRBuilder* builder, KrtTokenType op, KrtTokenType type, KrtIRValue old,
                                       KrtIRValue value) {
    if (irgen_is_float_token(type)) {
        KrtIROpcode fop = op == TOKEN_PLUS_ASSIGN    ? KRT_IR_FADD
                          : op == TOKEN_MINUS_ASSIGN ? KRT_IR_FSUB
                          : op == TOKEN_MUL_ASSIGN   ? KRT_IR_FMUL
                                                     : KRT_IR_FDIV;
        return KrtIrFloatBinary(builder, fop, KrtIrCast(builder, old, type), KrtIrCast(builder, value, type));
    }
    switch (op) {
    case TOKEN_PLUS_ASSIGN:
        return KrtIrAdd(builder, old, value);
    case TOKEN_MINUS_ASSIGN:
        return KrtIrSub(builder, old, value);
    case TOKEN_MUL_ASSIGN:
        return KrtIrMul(builder, old, value);
    case TOKEN_DIV_ASSIGN:
        return KrtIrDiv(builder, old, value);
    case TOKEN_MOD_ASSIGN:
        return KrtIrMod(builder, old, value);
    case TOKEN_AND_ASSIGN:
        return KrtIrAnd(builder, old, value);
    case TOKEN_OR_ASSIGN:
        return KrtIrOr(builder, old, value);
    case TOKEN_XOR_ASSIGN:
        return KrtIrXor(builder, old, value);
    case TOKEN_LSHIFT_ASSIGN:
        return KrtIrLshift(builder, old, value);
    case TOKEN_RSHIFT_ASSIGN:
        return KrtIrRshift(builder, old, value);
    default:
        assert(!"Invalid compound assignment operator");
        return value;
    }
}
static KrtIRValue krt_ir_generate_expression(KrtIRBuilder* builder, ASTNode* expr) {
    if (!builder || !expr) {
        return KRT_IMM_ZERO(builder);
    }
    switch (expr->type) {
    case AST_IDENTIFIER:
        return irgen_expr_identifier(builder, expr);
        break;
    case AST_THIS:
    case AST_BASE:
        /* 'base' is the same object as 'this'; only lookup and dispatch differ. */
        return g_field_init_active ? g_field_init_this : KrtIrArg(builder, 0);
    case AST_NULL:
        return KrtIrInteger(0, TOKEN_UINT64);
    case AST_NUMBER:
        return irgen_expr_number(builder, expr);
        break;
    case AST_BOOLEAN:
        return irgen_expr_boolean(builder, expr);
        break;
    case AST_STRING:
        return irgen_expr_string(builder, expr);
        break;
    case AST_CHAR_LITERAL:
        return irgen_expr_char_literal(builder, expr);
        break;
    case AST_NEW_EXPRESSION:
        return irgen_expr_new_expression(builder, expr);
        break;
    case AST_NEW_ARRAY_EXPRESSION:
        return irgen_expr_new_array_expression(builder, expr);
        break;
    case AST_BINARY_OPERATION:
        return irgen_expr_binary_operation(builder, expr);
        break;
    case AST_UNARY_OPERATION:
        return irgen_expr_unary_operation(builder, expr);
        break;
    case AST_MEMBER_ACCESS:
        return irgen_expr_member_access(builder, expr);
        break;
    case AST_CALL:
        return irgen_expr_call(builder, expr);
        break;
    case AST_TERNARY_OPERATION:
        return irgen_expr_ternary_operation(builder, expr);
        break;
    case AST_ARRAY_LITERAL:
        return irgen_expr_array_literal(builder, expr);
        break;
    case AST_ARRAY_ACCESS:
        return irgen_expr_array_access(builder, expr);
        break;
    case AST_LAMBDA_EXPRESSION:
        return irgen_expr_lambda_expression(builder, expr);
        break;
    case AST_UNSAFE_CALL:
        return irgen_expr_unsafe_call(builder, expr);
        break;
    case AST_IS_EXPRESSION:
        return irgen_checked_cast_local(builder, krt_ir_generate_expression(builder, expr->data.is_expr.expression),
                                        expr->declared_type, true, expr->data.is_expr.binding_name);
    case AST_AS_EXPRESSION:
        if (expr->declared_type.token == TOKEN_OBJECT) {
            ASTNode* source = expr->data.as_expr.expression;
            return irgen_box_for_object(builder, source, krt_ir_generate_expression(builder, source));
        }
        return irgen_checked_cast_local(builder, krt_ir_generate_expression(builder, expr->data.as_expr.expression),
                                        expr->declared_type, false, NULL);
    case AST_SIZEOF_EXPRESSION:
        if (expr->data.sizeof_expr.size_resolved) {
            return KrtIrImm(builder, expr->data.sizeof_expr.resolved_size);
        }
        return KrtIrImm(builder, KrtIrSizeFromToken(expr->data.sizeof_expr.type_token));
    case AST_INTERPOLATED_STRING:
        return irgen_expr_interpolated_string(builder, expr);
        break;
    case AST_TUPLE_EXPRESSION:
        return irgen_expr_tuple_expression(builder, expr);
        break;
    case AST_TUPLE_ELEMENT_ACCESS:
        return KrtIrTyped(builder,
                          KrtIrLoadPtrSized(builder,
                                            krt_ir_generate_expression(builder, expr->data.tuple_element_access.tuple),
                                            expr->data.tuple_element_access.index * KRT_IRGEN_POINTER_SIZE, 8),
                          TOKEN_UINT64);
    case AST_CAST_EXPRESSION:
        return irgen_expr_cast_expression(builder, expr);
        break;
    case AST_DELEGATE_DECLARATION:
    case AST_DELEGATE_TYPE:
        /* A delegate value is a machine word. */
        return KrtIrImm(builder, KRT_IRGEN_POINTER_SIZE);
    case AST_POINTER_TYPE:
        return irgen_size_of_pointer(builder);
    case AST_TUPLE_TYPE: {
        int count = expr->data.tuple_type.element_count;
        return KrtIrImm(builder, (double)(count * KRT_IRGEN_POINTER_SIZE));
    }
    case AST_POINTER_ASSIGNMENT: {
        KrtIRValue pointer = KrtIrCast(
            builder, krt_ir_generate_expression(builder, expr->data.pointer_assignment.pointer), TOKEN_UINT64);
        KrtSourceType target_type = expr->resolved_type;
        KrtTokenType type = irgen_ref_slot_type(builder, target_type);
        int size = KrtIrSizeFromToken(type);
        KrtTokenType op = expr->data.pointer_assignment.operator;
        if (!KrtSourceIsPointer(target_type) && is_string_token(KrtSourceStorage(target_type)) && op != TOKEN_ASSIGN) {
            if (op != TOKEN_PLUS_ASSIGN) {
                KRT_COMPILE_ERROR("String values only support += concatenation");
            }
            KrtIRValue old = KrtIrTyped(builder, KrtIrLoadPtrSized(builder, pointer, 0, size), TOKEN_UINT64);
            KrtIRValue rhs = krt_ir_generate_expression(builder, expr->data.pointer_assignment.value);
            rhs = convert_to_string_if_needed(builder, expr->data.pointer_assignment.value, rhs);
            KrtIRValue result = irgen_synth_strcat(builder, old, KrtIrCast(builder, rhs, TOKEN_UINT64));
            KrtIrStorePtrSized(builder, pointer, 0, result, size);
            return result;
        }
        KrtIRValue old = {0};
        if (op != TOKEN_ASSIGN) {
            old = KrtIrTyped(builder, KrtIrLoadPtrSized(builder, pointer, 0, size), type);
        }
        KrtIRValue value = irgen_value_for_source_type(builder, expr->data.pointer_assignment.value, target_type);
        if (op != TOKEN_ASSIGN) {
            if (KrtSourceIsPointer(target_type)) {
                value = KrtIrMul(builder, KrtIrCast(builder, value, TOKEN_UINT64),
                                 KrtIrInteger(irgen_array_element_size(builder, expr), TOKEN_UINT64));
            }
            value = irgen_compound_value(builder, op, type, old, value);
        }
        value = irgen_cast_scalar_value(builder, value, type);
        KrtIrStorePtrSized(builder, pointer, 0, value, size);
        return value;
    }
    case AST_POINTER_DEREFERENCE: {
        KrtTokenType type = KrtSourceStorage(expr->resolved_type);
        return KrtIrTyped(builder,
                          KrtIrLoadPtrSized(builder,
                                            krt_ir_generate_expression(builder, expr->data.pointer_deref.pointer), 0,
                                            KrtIrSizeFromToken(type)),
                          type);
    }
    case AST_ADDRESS_OF:
        return irgen_expr_address_of(builder, expr);
        break;
    case AST_STACKALLOC_EXPRESSION:
        return irgen_expr_stackalloc_expression(builder, expr);
        break;
    case AST_AWAIT_EXPRESSION:
        return irgen_await_task(builder, krt_ir_generate_expression(builder, expr->data.await_expr.expression));
    case AST_NULL_COALESCING:
        return irgen_nullable_value(builder, expr->data.null_coalescing.left, expr->data.null_coalescing.right);
    case AST_NULL_CONDITIONAL:
        return irgen_nullable_value(builder, expr, NULL);
    default:
        return void_val_return();
    }
}
static KrtIRValue void_val_return(void) {
    KrtIRValue v = {0};
    v.type = KRT_IR_VALUE_VOID;
    return v;
}
static void irgen_stmt_assignment(KrtIRBuilder* builder, ASTNode* stmt) {
    KrtIRValue value = irgen_value_for_source_type(builder, stmt->data.assignment.value, stmt->resolved_type);
    const char* target_name = stmt->data.assignment.name;
    const char* current_class = krt_ir_current_class_context(builder);
    if (stmt->is_implicit_field) {
        KrtIRValue base = g_field_init_active ? g_field_init_this : KrtIrArg(builder, 0);
        irgen_store_field(builder, base, current_class, target_name, value);
        return;
    }
    if (current_class && target_name && !KrtIrVarTypeFind(builder, target_name, NULL, NULL)) {
        char* mangled = krt_ir_mangle_static_member(current_class, target_name);
        if (mangled) {
            KrtIRGlobal* global = KrtIrModuleFindGlobal(builder->module, mangled);
            if (global) {
                KrtIrStore(builder, mangled, value);
                KRT_IRGEN_FREE(mangled);
                return;
            }
            KRT_IRGEN_FREE(mangled);
        }
    }
    KrtIrStore(builder, KrtIrVarTypeResolveIRName(builder, target_name), value);
}
static void irgen_stmt_compound_assignment(KrtIRBuilder* builder, ASTNode* stmt) {
    const char* name = stmt->data.compound_assignment.name;
    const char* owner = krt_ir_current_class_context(builder);
    KrtIRValue base = g_field_init_active ? g_field_init_this : KrtIrArg(builder, 0);
    KrtIRValue current_val = stmt->is_implicit_field ? irgen_load_field(builder, base, owner, name)
                                                     : KrtIrLoad(builder, KrtIrVarTypeResolveIRName(builder, name));
    if (irgen_may_mutate(stmt->data.compound_assignment.value)) {
        current_val = irgen_capture(builder, current_val);
    }
    KrtIRValue rhs = krt_ir_generate_expression(builder, stmt->data.compound_assignment.value);
    KrtIRValue result;
    if (!KrtSourceIsPointer(stmt->resolved_type) && is_string_token(KrtSourceStorage(stmt->resolved_type))) {
        if (stmt->data.compound_assignment.operator != TOKEN_PLUS_ASSIGN) {
            KRT_COMPILE_ERROR("String values only support += concatenation");
        }
        rhs = convert_to_string_if_needed(builder, stmt->data.compound_assignment.value, rhs);
        result = irgen_synth_strcat(builder, KrtIrCast(builder, current_val, TOKEN_UINT64),
                                    KrtIrCast(builder, rhs, TOKEN_UINT64));
    } else {
        if (stmt->resolved_type.pointer_depth) {
            KrtSourceType element = stmt->resolved_type;
            element.pointer_depth--;
            rhs = KrtIrMul(builder, KrtIrCast(builder, rhs, TOKEN_UINT64),
                           KrtIrInteger(KrtIrSizeFromToken(KrtSourceStorage(element)), TOKEN_UINT64));
        }
        result = irgen_compound_value(builder, stmt->data.compound_assignment.operator,
                                      KrtSourceStorage(stmt->resolved_type), current_val, rhs);
    }
    if (stmt->is_implicit_field) {
        irgen_store_field(builder, base, owner, name, result);
    } else {
        KrtIrStore(builder, KrtIrVarTypeResolveIRName(builder, name), result);
    }
}
static void irgen_stmt_array_assignment(KrtIRBuilder* builder, ASTNode* stmt) {
    ASTNode* array_expr = stmt->data.array_assignment.array;
    ASTNode* index_expr = stmt->data.array_assignment.index;
    int element_size = irgen_array_element_size(builder, array_expr);
    KrtIRValue base = KrtIrCast(builder, krt_ir_generate_expression(builder, array_expr), TOKEN_UINT64);
    KrtIRValue index = krt_ir_generate_expression(builder, index_expr);
    index = KrtIrCheckedArrayIndex(builder, base, index, array_expr, index_expr);
    KrtTokenType element_type = irgen_array_element_type(builder, array_expr);
    KrtSourceType element_source = array_expr->resolved_type;
    element_source.is_array = false;
    const char* struct_name = irgen_struct_type_name(builder, element_source);
    KrtIRValue value;
    if (struct_name) {
        KrtIRValue raw = krt_ir_generate_expression(builder, stmt->data.array_assignment.value);
        value = irgen_clone_struct(builder, raw, struct_name);
    } else if (irgen_type_is_interface(builder, element_source) &&
               irgen_struct_type_name(builder, stmt->data.array_assignment.value->resolved_type)) {
        KrtIRValue raw = krt_ir_generate_expression(builder, stmt->data.array_assignment.value);
        value = irgen_clone_struct(builder, raw, stmt->data.array_assignment.value->resolved_type.type_name);
    } else {
        value = irgen_value_for_type(builder, stmt->data.array_assignment.value, element_type);
    }
    if (!KrtTokenIntegerBits(element_type) && !irgen_is_float_token(element_type) && element_type != TOKEN_BOOL &&
        element_type != TOKEN_CHAR) {
        value = KrtIrCast(builder, value, TOKEN_UINT64);
    }
    KrtIrArrayStoreSized(builder, base, index, value, element_size);
    return;
}
static void irgen_stmt_if_statement(KrtIRBuilder* builder, ASTNode* stmt) {
    int vt_saved = builder->var_type_count;
    KrtIRValue cond = krt_ir_generate_expression(builder, stmt->data.if_stmt.condition);
    char labels[3][32];
    for (int i = 0; i < 3; i++) {
        snprintf(labels[i], sizeof(labels[i]), "%s_%d",
                 i == 0   ? "if_true"
                 : i == 1 ? "if_false"
                          : "if_end",
                 builder->label_counter++);
    }
    KrtIRBasicBlock* blocks[3] = {irgen_create_block(builder, labels[0]), irgen_create_block(builder, labels[1]),
                                  irgen_create_block(builder, labels[2])};
    KrtIrBranch(builder, cond, blocks[0], blocks[1]);
    KrtIrBlockSetCurrent(builder, blocks[0]);
    krt_ir_generate_statement(builder, stmt->data.if_stmt.then_branch);
    KrtIrJump(builder, blocks[2]);
    KrtIrVarTypeTruncate(builder, vt_saved);
    KrtIrBlockSetCurrent(builder, blocks[1]);
    if (stmt->data.if_stmt.else_branch) {
        krt_ir_generate_statement(builder, stmt->data.if_stmt.else_branch);
        KrtIrJump(builder, blocks[2]);
    } else {
        KrtIrJump(builder, blocks[2]);
    }
    KrtIrBlockSetCurrent(builder, blocks[2]);
    return;
}
static void irgen_stmt_while_statement(KrtIRBuilder* builder, ASTNode* stmt) {
    char labels[3][32];
    for (int i = 0; i < 3; i++) {
        snprintf(labels[i], sizeof(labels[i]), "while_%s_%d",
                 i == 0   ? "cond"
                 : i == 1 ? "body"
                          : "end",
                 builder->label_counter++);
    }
    KrtIRBasicBlock* blocks[3] = {irgen_create_block(builder, labels[0]), irgen_create_block(builder, labels[1]),
                                  irgen_create_block(builder, labels[2])};
    KrtIrPushLoopContext(builder, blocks[0], blocks[2]);
    KrtIrJump(builder, blocks[0]);
    KrtIrBlockSetCurrent(builder, blocks[0]);
    KrtIrBranch(builder, krt_ir_generate_expression(builder, stmt->data.while_stmt.condition), blocks[1], blocks[2]);
    KrtIrBlockSetCurrent(builder, blocks[1]);
    krt_ir_generate_statement(builder, stmt->data.while_stmt.body);
    KrtIrJump(builder, blocks[0]);
    KrtIrBlockSetCurrent(builder, blocks[2]);
    KrtIrPopLoopContext(builder);
    return;
}
static void irgen_stmt_do_while_statement(KrtIRBuilder* builder, ASTNode* stmt) {
    char labels[3][32];
    for (int i = 0; i < 3; i++) {
        snprintf(labels[i], sizeof(labels[i]), "dowhile_%s_%d",
                 i == 0   ? "body"
                 : i == 1 ? "cond"
                          : "end",
                 builder->label_counter++);
    }
    KrtIRBasicBlock* blocks[3] = {irgen_create_block(builder, labels[0]), irgen_create_block(builder, labels[1]),
                                  irgen_create_block(builder, labels[2])};
    KrtIrPushLoopContext(builder, blocks[1], blocks[2]);
    KrtIrBlockSetCurrent(builder, blocks[0]);
    krt_ir_generate_statement(builder, stmt->data.do_while_stmt.body);
    KrtIrJump(builder, blocks[1]);
    KrtIrBlockSetCurrent(builder, blocks[1]);
    KrtIrBranch(builder, krt_ir_generate_expression(builder, stmt->data.do_while_stmt.condition), blocks[0], blocks[2]);
    KrtIrBlockSetCurrent(builder, blocks[2]);
    KrtIrPopLoopContext(builder);
    return;
}
static void irgen_stmt_for_statement(KrtIRBuilder* builder, ASTNode* stmt) {
    int vt_saved = builder->var_type_count;
    if (stmt->data.for_stmt.init) {
        switch (stmt->data.for_stmt.init->type) {
        case AST_ASSIGNMENT:
        case AST_COMPOUND_ASSIGNMENT:
        case AST_ARRAY_ASSIGNMENT:
        case AST_VARIABLE_DECLARATION:
        case AST_BLOCK:
            krt_ir_generate_statement(builder, stmt->data.for_stmt.init);
            break;
        default:
            krt_ir_generate_expression(builder, stmt->data.for_stmt.init);
            break;
        }
    }
    char labels[4][32];
    for (int i = 0; i < 4; i++) {
        snprintf(labels[i], sizeof(labels[i]), "for_%s_%d",
                 i == 0   ? "cond"
                 : i == 1 ? "body"
                 : i == 2 ? "incr"
                          : "end",
                 builder->label_counter++);
    }
    KrtIRBasicBlock* blocks[4] = {irgen_create_block(builder, labels[0]), irgen_create_block(builder, labels[1]),
                                  irgen_create_block(builder, labels[2]), irgen_create_block(builder, labels[3])};
    KrtIrPushLoopContext(builder, blocks[2], blocks[3]);
    KrtIrJump(builder, blocks[0]);
    KrtIrBlockSetCurrent(builder, blocks[0]);
    KrtIRValue cond_val = stmt->data.for_stmt.condition
                              ? krt_ir_generate_expression(builder, stmt->data.for_stmt.condition)
                              : KRT_IMM_ONE(builder);
    if (cond_val.type == KRT_IR_VALUE_VOID) {
        cond_val = KRT_IMM_ONE(builder);
    }
    KrtIrBranch(builder, cond_val, blocks[1], blocks[3]);
    KrtIrBlockSetCurrent(builder, blocks[1]);
    int body_vt = builder->var_type_count;
    krt_ir_generate_statement(builder, stmt->data.for_stmt.body);
    KrtIrVarTypeTruncate(builder, body_vt);
    KrtIrJump(builder, blocks[2]);
    KrtIrBlockSetCurrent(builder, blocks[2]);
    int incr_vt = builder->var_type_count;
    if (stmt->data.for_stmt.increment) {
        switch (stmt->data.for_stmt.increment->type) {
        case AST_ASSIGNMENT:
        case AST_COMPOUND_ASSIGNMENT:
        case AST_ARRAY_ASSIGNMENT:
        case AST_VARIABLE_DECLARATION:
        case AST_BLOCK:
            krt_ir_generate_statement(builder, stmt->data.for_stmt.increment);
            break;
        default:
            krt_ir_generate_expression(builder, stmt->data.for_stmt.increment);
            break;
        }
    }
    KrtIrVarTypeTruncate(builder, incr_vt);
    KrtIrJump(builder, blocks[0]);
    KrtIrBlockSetCurrent(builder, blocks[3]);
    KrtIrPopLoopContext(builder);
    KrtIrVarTypeTruncate(builder, vt_saved);
    return;
}
static void irgen_stmt_foreach_statement(KrtIRBuilder* builder, ASTNode* stmt) {
    char* var_name = stmt->data.foreach_stmt.var_name;
    ASTNode* iterable_expr = stmt->data.foreach_stmt.iterable;
    bool iterable_is_string = irgen_is_string_expression(builder, iterable_expr);
    KrtTokenType element_type = iterable_is_string ? TOKEN_CHAR : irgen_array_element_type(builder, iterable_expr);
    if (element_type == TOKEN_EOF) {
        element_type = TOKEN_UINT64;
    }
    int element_size = KrtIrSizeFromToken(element_type);
    if (element_size <= 0) {
        element_type = TOKEN_UINT64;
        element_size = KRT_IRGEN_POINTER_SIZE;
    }
    bool managed = !iterable_is_string && KrtIrArrayExprIsManaged(builder, iterable_expr);
    KrtIRValue iterable_value = krt_ir_generate_expression(builder, iterable_expr);
    int vt_saved = builder->var_type_count;
    char index_var[64];
    snprintf(index_var, sizeof(index_var), "__krt_foreach_idx_%d", builder->label_counter++);
    KrtIrVarTypePush(builder, index_var, (int)TOKEN_INT64, 0);
    const char* index_slot = KrtIrVarTypeResolveIRName(builder, index_var);
    KrtIrAlloc(builder, index_slot);
    KrtIrStore(builder, index_slot, KrtIrCast(builder, KRT_IMM_ZERO(builder), TOKEN_INT64));
    KrtIrVarTypePush(builder, var_name, (int)element_type, 0);
    const char* var_slot = KrtIrVarTypeResolveIRName(builder, var_name);
    KrtIrAlloc(builder, var_slot);
    KrtIRValue array_len;
    if (iterable_is_string) {
        array_len = KrtIrCast(builder, KrtIrSynthStrlen(builder, iterable_value), TOKEN_INT64);
    } else if (!managed) {
        array_len = KrtIrCast(builder, KRT_IMM_ZERO(builder), TOKEN_INT64);
    } else {
        char len_slot[64];
        snprintf(len_slot, sizeof(len_slot), "__krt_foreach_len_%d", builder->label_counter++);
        KrtIrVarTypePush(builder, len_slot, (int)TOKEN_INT64, 0);
        const char* len_slot_name = KrtIrVarTypeResolveIRName(builder, len_slot);
        KrtIrAlloc(builder, len_slot_name);
        KrtIrStore(builder, len_slot_name, KrtIrCast(builder, KRT_IMM_ZERO(builder), TOKEN_INT64));
        char present_label[64], len_end_label[64];
        int id = builder->label_counter++;
        snprintf(present_label, sizeof(present_label), "foreach_len_present_%d", id);
        snprintf(len_end_label, sizeof(len_end_label), "foreach_len_end_%d", id);
        KrtIRBasicBlock* present = irgen_create_block(builder, present_label);
        KrtIRBasicBlock* len_end = irgen_create_block(builder, len_end_label);
        KrtIRValue pointer = KrtIrCast(builder, iterable_value, TOKEN_UINT64);
        KrtIrBranch(builder, KrtIrCompare(builder, KRT_IR_NE, pointer, KRT_IMM_ZERO(builder)), present, len_end);
        KrtIrBlockSetCurrent(builder, present);
        KrtIRValue element_count =
            KrtIrLoadPtrSized(builder, pointer, -KRT_IRGEN_HEAP_HEADER_SIZE, KRT_IRGEN_POINTER_SIZE);
        KrtIrStore(builder, len_slot_name, KrtIrCast(builder, element_count, TOKEN_INT64));
        KrtIrJump(builder, len_end);
        KrtIrBlockSetCurrent(builder, len_end);
        array_len = KrtIrLoad(builder, len_slot_name);
    }
    char loop_labels[4][32];
    for (int i = 0; i < 4; i++) {
        snprintf(loop_labels[i], sizeof(loop_labels[i]), "foreach_%s_%d",
                 i == 0   ? "cond"
                 : i == 1 ? "body"
                 : i == 2 ? "latch"
                          : "end",
                 builder->label_counter++);
    }
    KrtIRBasicBlock* cond_block = irgen_create_block(builder, loop_labels[0]);
    KrtIRBasicBlock* body_block = irgen_create_block(builder, loop_labels[1]);
    KrtIRBasicBlock* latch_block = irgen_create_block(builder, loop_labels[2]);
    KrtIRBasicBlock* end_block = irgen_create_block(builder, loop_labels[3]);
    KrtIrPushLoopContext(builder, latch_block, end_block);
    KrtIrJump(builder, cond_block);
    KrtIrBlockSetCurrent(builder, cond_block);
    KrtIRValue index_value = KrtIrLoad(builder, index_slot);
    KrtIRValue cond = KrtIrCompare(builder, KRT_IR_LT, index_value, array_len);
    KrtIrBranch(builder, cond, body_block, end_block);
    KrtIrBlockSetCurrent(builder, body_block);
    KrtIRValue current_index = KrtIrLoad(builder, index_slot);
    KrtIRValue offset =
        (element_size <= 1) ? current_index : KrtIrMul(builder, current_index, KrtIrImm(builder, element_size));
    KrtIRValue element_addr = KrtIrAdd(builder, KrtIrCast(builder, iterable_value, TOKEN_UINT64), offset);
    KrtIRValue element_value =
        KrtIrTyped(builder, KrtIrLoadPtrSized(builder, element_addr, 0, element_size), element_type);
    if (!iterable_is_string) {
        KrtSourceType iter_source = iterable_expr->resolved_type;
        iter_source.is_array = false;
        const char* struct_name = irgen_struct_type_name(builder, iter_source);
        if (struct_name) {
            element_value = irgen_clone_struct(builder, element_value, struct_name);
        }
    }
    KrtIrStore(builder, var_slot, element_value);
    krt_ir_generate_statement(builder, stmt->data.foreach_stmt.body);
    KrtIrJump(builder, latch_block);
    KrtIrBlockSetCurrent(builder, latch_block);
    KrtIrStore(builder, index_slot, KrtIrAdd(builder, KrtIrLoad(builder, index_slot), KRT_IMM_ONE(builder)));
    KrtIrJump(builder, cond_block);
    KrtIrBlockSetCurrent(builder, end_block);
    KrtIrPopLoopContext(builder);
    KrtIrVarTypeTruncate(builder, vt_saved);
}
static bool irgen_block_is_terminated(KrtIRBuilder* builder) {
    KrtIRInst* last = builder->current_block ? KrtIrBlockGetLastInst(builder->current_block) : NULL;
    return last && (last->opcode == KRT_IR_RETURN || last->opcode == KRT_IR_JUMP || last->opcode == KRT_IR_BRANCH);
}
static void irgen_stmt_switch_statement(KrtIRBuilder* builder, ASTNode* stmt) {
    KrtIRValue cond = krt_ir_generate_expression(builder, stmt->data.switch_stmt.expression);
    char end_label[32];
    int end_label_id = builder->label_counter++;
    snprintf(end_label, sizeof(end_label), "end_%d", end_label_id);
    KrtIRBasicBlock* end_block = irgen_create_block(builder, end_label);
    int case_count = stmt->data.switch_stmt.case_count;
    char** case_labels = NULL;
    KrtIRBasicBlock** case_blocks = NULL;
    KrtIRBasicBlock** compare_blocks = NULL;
    KrtIRBasicBlock* default_block = NULL;
    char* default_label = NULL;
    if (case_count > 0) {
        case_labels = (char**)KRT_CALLOC((size_t)case_count, sizeof(char*));
        case_blocks = (KrtIRBasicBlock**)KRT_CALLOC((size_t)case_count, sizeof(KrtIRBasicBlock*));
        compare_blocks = (KrtIRBasicBlock**)KRT_CALLOC((size_t)case_count, sizeof(KrtIRBasicBlock*));
        if (!case_labels || !case_blocks || !compare_blocks) {
            KRT_IRGEN_FREE(case_labels);
            KRT_IRGEN_FREE(case_blocks);
            KRT_IRGEN_FREE(compare_blocks);
            KRT_COMPILE_ERROR("Unable to allocate switch dispatch tables");
        }
        for (int i = 0; i < case_count; i++) {
            case_labels[i] = (char*)KRT_MALLOC(64);
            if (!case_labels[i]) {
                for (int j = 0; j < case_count; j++) {
                    KRT_IRGEN_FREE(case_labels[j]);
                }
                KRT_IRGEN_FREE(case_labels);
                KRT_IRGEN_FREE(case_blocks);
                KRT_IRGEN_FREE(compare_blocks);
                KRT_COMPILE_ERROR("Unable to allocate switch case label");
            }
            int case_label_id = builder->label_counter++;
            snprintf(case_labels[i], 64, "case_body_%d_%d", case_label_id, i + 1);
            case_blocks[i] = irgen_create_block(builder, case_labels[i]);
            char compare_label[64];
            snprintf(compare_label, sizeof(compare_label), "case_cmp_%d_%d", case_label_id, i + 1);
            compare_blocks[i] = irgen_create_block(builder, compare_label);
            if (!case_blocks[i] || !compare_blocks[i]) {
                for (int j = 0; j < case_count; j++) {
                    KRT_IRGEN_FREE(case_labels[j]);
                }
                KRT_IRGEN_FREE(case_labels);
                KRT_IRGEN_FREE(case_blocks);
                KRT_IRGEN_FREE(compare_blocks);
                KRT_COMPILE_ERROR("Unable to create switch case block");
            }
        }
    }
    if (stmt->data.switch_stmt.default_case) {
        default_label = (char*)KRT_MALLOC(64);
        if (!default_label) {
            for (int j = 0; j < case_count; j++) {
                KRT_IRGEN_FREE(case_labels[j]);
            }
            KRT_IRGEN_FREE(case_labels);
            KRT_IRGEN_FREE(case_blocks);
            KRT_IRGEN_FREE(compare_blocks);
            KRT_COMPILE_ERROR("Unable to allocate switch default label");
        }
        int default_label_id = builder->label_counter++;
        snprintf(default_label, 64, "default_%d", default_label_id);
        default_block = irgen_create_block(builder, default_label);
        if (!default_block) {
            for (int j = 0; j < case_count; j++) {
                KRT_IRGEN_FREE(case_labels[j]);
            }
            KRT_IRGEN_FREE(case_labels);
            KRT_IRGEN_FREE(case_blocks);
            KRT_IRGEN_FREE(compare_blocks);
            KRT_IRGEN_FREE(default_label);
            KRT_COMPILE_ERROR("Unable to create switch default block");
        }
    }
    KrtIRBasicBlock* outer_continue = KrtIrGetCurrentContinueBlock(builder);
    KrtIrPushLoopContext(builder, outer_continue, end_block);
    KrtIRBasicBlock* first_target = case_count > 0 ? compare_blocks[0] : (default_block ? default_block : end_block);
    KrtIrJump(builder, first_target);
    for (int i = 0; i < case_count; i++) {
        KrtIrBlockSetCurrent(builder, compare_blocks[i]);
        KrtIRValue case_value =
            krt_ir_generate_expression(builder, stmt->data.switch_stmt.cases[i]->data.case_clause.value);
        KrtIRValue cmp_result = KrtIrCompare(builder, KRT_IR_EQ, cond, case_value);
        KrtIRBasicBlock* next =
            (i < case_count - 1) ? compare_blocks[i + 1] : (default_block ? default_block : end_block);
        KrtIrBranch(builder, cmp_result, case_blocks[i], next);
    }
    for (int i = 0; i < case_count; i++) {
        KrtIrBlockSetCurrent(builder, case_blocks[i]);
        krt_ir_generate_statement(builder, stmt->data.switch_stmt.cases[i]);
        if (!irgen_block_is_terminated(builder)) {
            KrtIrJump(builder, end_block);
        }
    }
    if (default_block) {
        KrtIrBlockSetCurrent(builder, default_block);
        krt_ir_generate_statement(builder, stmt->data.switch_stmt.default_case);
        if (!irgen_block_is_terminated(builder)) {
            KrtIrJump(builder, end_block);
        }
    }
    KrtIrBlockSetCurrent(builder, end_block);
    KrtIrNop(builder);
    KrtIrPopLoopContext(builder);
    if (case_labels) {
        for (int i = 0; i < case_count; i++) {
            KRT_IRGEN_FREE(case_labels[i]);
        }
        KRT_IRGEN_FREE(case_labels);
    }
    KRT_IRGEN_FREE(case_blocks);
    KRT_IRGEN_FREE(compare_blocks);
    KRT_IRGEN_FREE(default_label);
    return;
}
/* Exits from a protected body are lowered after the body, with its local
 * variables out of scope. The value of a return expression has already been
 * computed before its cleanup, even if the cleanup mutates the same variable. */
typedef struct KrtIrGuardExit {
    KrtIRBasicBlock* cleanup;
    KrtIRBasicBlock* target;
    KrtIRValue value;
    struct KrtIrGuardExit* next;
} KrtIrGuardExit;
typedef struct KrtIrGuard {
    struct KrtIrGuard* parent;
    KrtIRFunction* function;
    int loop_depth;
    KrtIrGuardExit* exits;
} KrtIrGuard;
static void irgen_exit_statement(KrtIRBuilder* builder, KrtIRBasicBlock* target, KrtIRValue value) {
    KrtIrGuard* guard = builder->guard;
    if (guard && guard->function == builder->current_function &&
        (!target || builder->loop_stack_size <= guard->loop_depth)) {
        char label[64];
        snprintf(label, sizeof(label), "cleanup_exit_%d", builder->label_counter++);
        KrtIrGuardExit* pending = KRT_MALLOC(sizeof(*pending));
        if (!pending) {
            KRT_COMPILE_ERROR("Unable to allocate guard exit record");
        }
        pending->cleanup = irgen_create_block(builder, label);
        pending->target = target;
        if (!target && (value.type == KRT_IR_VALUE_VAR || value.type == KRT_IR_VALUE_ARG)) {
            value = KrtIrCast(builder, value, builder->current_function->return_type);
        }
        pending->value = value;
        pending->next = guard->exits;
        guard->exits = pending;
        KrtIrJump(builder, pending->cleanup);
    } else if (target) {
        KrtIrJump(builder, target);
    } else {
        KrtIrReturn(builder, value);
    }
}
static void irgen_stmt_break_statement(KrtIRBuilder* builder, ASTNode* stmt) {
    (void)stmt;
    KrtIRBasicBlock* break_block = KrtIrGetCurrentBreakBlock(builder);
    if (break_block) {
        irgen_exit_statement(builder, break_block, KRT_IMM_ZERO(builder));
    }
    return;
}
static void irgen_stmt_continue_statement(KrtIRBuilder* builder, ASTNode* stmt) {
    (void)stmt;
    KrtIRBasicBlock* continue_block = KrtIrGetCurrentContinueBlock(builder);
    if (continue_block) {
        irgen_exit_statement(builder, continue_block, KRT_IMM_ZERO(builder));
    }
    return;
}
static void irgen_stmt_delete_statement(KrtIRBuilder* builder, ASTNode* stmt) {
    /* A stackalloc buffer has no mmap header, so freeing it would munmap an
     * invalid address. */
    ASTNode* value = stmt->data.delete_stmt.value;
    if (!value) {
        return;
    }
    if (value->type == AST_STACKALLOC_EXPRESSION) {
        KRT_COMPILE_ERROR("delete cannot be applied to a stackalloc buffer; it is not heap allocated");
    }
    KrtIRValue obj = krt_ir_generate_expression(builder, value);
    if (!KrtIrArrayExprIsManaged(builder, value)) {
        /* A view over caller-supplied storage or a string view has no heap
         * allocation header; delete is a no-op rather than an invalid munmap. */
        return;
    }
    irgen_free_memory(builder, obj);
}
static void irgen_stmt_fixed_statement(KrtIRBuilder* builder, ASTNode* stmt) {
    ASTNode* expression = stmt->data.fixed_statement.expression;
    const char* name = stmt->data.fixed_statement.variable_name;
    KrtIRValue value = krt_ir_generate_expression(builder, expression);
    if (!name) {
        krt_ir_generate_statement(builder, stmt->data.fixed_statement.body);
        return;
    }
    KrtSourceType target = stmt->declared_type;
    if (!target.token && !target.type_name && !target.pointer_depth && !target.function) {
        target = expression ? expression->resolved_type : (KrtSourceType){0};
    }
    value = irgen_convert_value_for_target(builder, expression, value, target);
    int vt_saved = builder->var_type_count;
    KrtIrVarTypePush(builder, name, (int)KrtSourceStorage(target), 0);
    const char* slot = KrtIrVarTypeResolveIRName(builder, name);
    KrtIrAlloc(builder, slot);
    KrtIrStore(builder, slot, value);
    krt_ir_generate_statement(builder, stmt->data.fixed_statement.body);
    KrtIrVarTypeTruncate(builder, vt_saved);
}
/* ---- exception runtime (try/catch/throw) ---------------------------------- */
/* Layout shared with the backend setjmp/longjmp stubs. */
#define KRT_JMP_BUF_SIZE 240
#define KRT_JMP_BUF_PREV_HANDLER_OFFSET 104
static void irgen_ensure_global(KrtIRBuilder* builder, const char* name) {
    if (!KrtIrModuleFindGlobal(builder->module, name)) {
        KrtIrModuleAddGlobal(builder, name, TOKEN_INT64);
    }
}
static KrtIRFunction* irgen_ensure_runtime_function(KrtIRBuilder* builder, const char* name, int param_count,
                                                    KrtTokenType return_type) {
    for (KrtIRFunction* f = builder->module->functions; f; f = f->next) {
        if (strcmp(f->name, name) == 0) {
            return f;
        }
    }
    KrtIRParam* params = NULL;
    if (param_count > 0) {
        params = (KrtIRParam*)KRT_CALLOC((size_t)param_count, sizeof(KrtIRParam));
        if (!params) {
            return NULL;
        }
        for (int i = 0; i < param_count; i++) {
            char param_name[16];
            snprintf(param_name, sizeof(param_name), "p%d", i);
            params[i].name = KRT_STRDUP(param_name);
            params[i].type = TOKEN_INT64;
            if (!params[i].name) {
                for (int k = 0; k < i; k++) {
                    KRT_FREE(params[k].name);
                }
                KRT_FREE(params);
                return NULL;
            }
        }
    }
    KrtIRFunction* func = KrtIrFunctionCreate(builder, name, params, param_count, return_type);
    if (params) {
        for (int i = 0; i < param_count; i++) {
            KRT_FREE(params[i].name);
        }
        KRT_FREE(params);
    }
    if (!func) {
        return NULL;
    }
    irgen_set_function_entry(builder, func);
    return func;
}
static void irgen_ensure_exception_runtime(KrtIRBuilder* builder) {
    if (KrtIrModuleFindGlobal(builder->module, "__krt_handler")) {
        return;
    }
    irgen_ensure_global(builder, "__krt_handler");
    irgen_ensure_global(builder, "__krt_exception");
    irgen_ensure_global(builder, "__krt_spare_handler");
    KrtIRFunction* saved_func = builder->current_function;
    KrtIRBasicBlock* saved_block = builder->current_block;
    /* The setjmp/longjmp stubs are emitted directly by the backends.  Create
     * them first so later runtime helpers resolve them as local calls. */
    if (!irgen_ensure_runtime_function(builder, "__krt_setjmp", 1, TOKEN_INT32) ||
        !irgen_ensure_runtime_function(builder, "__krt_longjmp", 2, TOKEN_VOID)) {
        KRT_COMPILE_ERROR("Unable to create exception runtime stub");
    }
    /* The parser enters a guard on every speculative parse. Reuse the
     * inactive handler chain, so storage follows nesting depth, not input size. */
    KrtIRFunction* acquire = irgen_ensure_runtime_function(builder, "__krt_acquire_handler", 0, TOKEN_INT64);
    if (!acquire || !acquire->entry_block) {
        KRT_COMPILE_ERROR("Unable to create exception handler allocator");
    }
    KrtIrBlockSetCurrent(builder, acquire->entry_block);
    /* KrtIrLoad denotes a mutable slot. Take a snapshot before changing the head. */
    KrtIRValue spare = KrtIrCast(builder, KrtIrLoad(builder, "__krt_spare_handler"), TOKEN_INT64);
    KrtIRBasicBlock* reuse = irgen_create_block(builder, "handler_reuse");
    KrtIRBasicBlock* fresh = irgen_create_block(builder, "handler_new");
    KrtIrBranch(builder, spare, reuse, fresh);
    KrtIrBlockSetCurrent(builder, reuse);
    KrtIrStore(builder, "__krt_spare_handler", KrtIrLoadPtr(builder, spare, KRT_JMP_BUF_PREV_HANDLER_OFFSET));
    KrtIrReturn(builder, spare);
    KrtIrBlockSetCurrent(builder, fresh);
    KrtIRValue fresh_buf = irgen_allocate_memory(builder, KrtIrImm(builder, KRT_JMP_BUF_SIZE));
    KrtIRBasicBlock* alloc_ok = irgen_create_block(builder, "handler_alloc_ok");
    KrtIRBasicBlock* alloc_fail = irgen_create_block(builder, "handler_alloc_fail");
    KrtIrBranch(builder, KrtIrCompare(builder, KRT_IR_NE, fresh_buf, KRT_IMM_ZERO(builder)), alloc_ok, alloc_fail);
    KrtIrBlockSetCurrent(builder, alloc_ok);
    KrtIrReturn(builder, fresh_buf);
    KrtIrBlockSetCurrent(builder, alloc_fail);
    KrtIRValue exit_status[1] = {KrtIrImm(builder, 1)};
    KrtIrSyscall(builder, KrtIrImm(builder, KRT_IRGEN_SYSCALL_EXIT), exit_status, 1);
    KrtIrReturn(builder, KRT_IMM_ZERO(builder));
    /* void __krt_try_enter(void* buf) */
    KrtIRFunction* enter = irgen_ensure_runtime_function(builder, "__krt_try_enter", 1, TOKEN_VOID);
    if (!enter || !enter->entry_block) {
        KRT_COMPILE_ERROR("Unable to create exception try_enter helper");
    }
    KrtIrBlockSetCurrent(builder, enter->entry_block);
    KrtIRValue prev = KrtIrLoad(builder, "__krt_handler");
    KrtIRValue prev_slot = KrtIrAdd(builder, KrtIrArg(builder, 0), KrtIrImm(builder, KRT_JMP_BUF_PREV_HANDLER_OFFSET));
    KrtIrStorePtr(builder, prev_slot, 0, prev);
    KrtIrStore(builder, "__krt_handler", KrtIrArg(builder, 0));
    KrtIrReturn(builder, KRT_IMM_ZERO(builder));
    /* void __krt_try_leave(void) */
    KrtIRFunction* leave = irgen_ensure_runtime_function(builder, "__krt_try_leave", 0, TOKEN_VOID);
    if (!leave || !leave->entry_block) {
        KRT_COMPILE_ERROR("Unable to create exception try_leave helper");
    }
    KrtIrBlockSetCurrent(builder, leave->entry_block);
    KrtIRValue buf = KrtIrCast(builder, KrtIrLoad(builder, "__krt_handler"), TOKEN_INT64);
    KrtIRValue leave_slot = KrtIrAdd(builder, buf, KrtIrImm(builder, KRT_JMP_BUF_PREV_HANDLER_OFFSET));
    KrtIrStore(builder, "__krt_handler", KrtIrLoadPtr(builder, leave_slot, 0));
    KrtIrStorePtr(builder, leave_slot, 0, KrtIrLoad(builder, "__krt_spare_handler"));
    KrtIrStore(builder, "__krt_spare_handler", buf);
    KrtIrReturn(builder, KRT_IMM_ZERO(builder));
    /* void __krt_throw(void* exception) */
    KrtIRFunction* throw_func = irgen_ensure_runtime_function(builder, "__krt_throw", 1, TOKEN_VOID);
    if (!throw_func || !throw_func->entry_block) {
        KRT_COMPILE_ERROR("Unable to create exception throw helper");
    }
    KrtIrBlockSetCurrent(builder, throw_func->entry_block);
    KrtIrStore(builder, "__krt_exception", KrtIrArg(builder, 0));
    KrtIRValue throw_args[2] = {KrtIrLoad(builder, "__krt_handler"), KrtIrImm(builder, 1)};
    KrtIrCall(builder, "__krt_longjmp", throw_args, 2);
    KrtIrReturn(builder, KRT_IMM_ZERO(builder));
    builder->current_function = saved_func;
    builder->current_block = saved_block;
}
static void irgen_stmt_throw_statement(KrtIRBuilder* builder, ASTNode* stmt) {
    irgen_ensure_exception_runtime(builder);
    KrtIRValue exception;
    if (stmt->data.throw_stmt.is_rethrow || !stmt->data.throw_stmt.exception_expr) {
        exception = KrtIrLoad(builder, "__krt_exception");
    } else {
        exception = krt_ir_generate_expression(builder, stmt->data.throw_stmt.exception_expr);
        exception = irgen_prepare_thrown_value(builder, stmt->data.throw_stmt.exception_expr, exception);
    }
    KrtIRValue args[1] = {exception};
    KrtIrCall(builder, "__krt_throw", args, 1);
    return;
}
static void irgen_guard_run_cleanup(KrtIRBuilder* builder, ASTNode* cleanup) {
    if (cleanup) {
        krt_ir_generate_block(builder, cleanup);
    }
}
static void irgen_guard_cleanup(KrtIRBuilder* builder, ASTNode* cleanup) {
    KrtIrCall(builder, "__krt_try_leave", NULL, 0);
    irgen_guard_run_cleanup(builder, cleanup);
}
static bool irgen_guard_terminated(KrtIRBuilder* builder) {
    KrtIRInst* last = KrtIrBlockGetLastInst(builder->current_block);
    return last && (last->opcode == KRT_IR_RETURN || last->opcode == KRT_IR_JUMP || last->opcode == KRT_IR_BRANCH);
}
typedef struct KrtIrCatchInfo {
    KrtIRBasicBlock* check;
    KrtIRBasicBlock* body;
    KrtTokenType scalar_token;
    int class_root;
    int catch_all;
} KrtIrCatchInfo;
static void irgen_guarded_body(KrtIRBuilder* builder, ASTNode* body, ASTNode** clauses, int clause_count,
                               ASTNode* cleanup) {
    irgen_ensure_exception_runtime(builder);
    char labels[3][48];
    int id = builder->label_counter++;
    for (int i = 0; i < 3; i++) {
        snprintf(labels[i], sizeof(labels[i]), "guard_%d_%d", id, i);
    }
    KrtIRBasicBlock* normal = irgen_create_block(builder, labels[0]);
    KrtIRBasicBlock* handler = irgen_create_block(builder, labels[1]);
    KrtIRBasicBlock* after = irgen_create_block(builder, labels[2]);
    KrtIRValue buf = KrtIrCall(builder, "__krt_acquire_handler", NULL, 0);
    KrtIrCall(builder, "__krt_try_enter", &buf, 1);
    KrtIRValue resumed = KrtIrCall(builder, "__krt_setjmp", &buf, 1);
    KrtIrBranch(builder, resumed, handler, normal);
    int vt_saved = builder->var_type_count;
    KrtIrGuard guard = {builder->guard, builder->current_function, builder->loop_stack_size, NULL};
    builder->guard = &guard;
    KrtIrBlockSetCurrent(builder, normal);
    krt_ir_generate_statement(builder, body);
    builder->guard = guard.parent;
    KrtIrVarTypeTruncate(builder, vt_saved);
    if (!irgen_guard_terminated(builder)) {
        irgen_guard_cleanup(builder, cleanup);
        if (!irgen_guard_terminated(builder)) {
            KrtIrJump(builder, after);
        }
    }
    /* Pop before catch/finally so an exception from either propagates outward. */
    KrtIrBlockSetCurrent(builder, handler);
    KrtIRValue exception = KrtIrCast(builder, KrtIrLoad(builder, "__krt_exception"), TOKEN_INT64);
    KrtIrCall(builder, "__krt_try_leave", NULL, 0);
    if (clause_count <= 0 || !clauses) {
        irgen_guard_run_cleanup(builder, cleanup);
        if (!irgen_guard_terminated(builder)) {
            KrtIRValue throw_args[1] = {exception};
            KrtIrCall(builder, "__krt_throw", throw_args, 1);
            KrtIrJump(builder, after);
        }
    } else {
        KrtIrCatchInfo* info = (KrtIrCatchInfo*)KRT_CALLOC((size_t)clause_count + 1, sizeof(*info));
        if (!info) {
            KRT_COMPILE_ERROR("Unable to allocate catch dispatch table");
        }
        info[0].check = handler;
        for (int i = 1; i <= clause_count; i++) {
            char check_label[64];
            snprintf(check_label, sizeof(check_label), "catch_check_%d_%d", id, i);
            info[i].check = irgen_create_block(builder, check_label);
            if (!info[i].check) {
                KRT_FREE(info);
                KRT_COMPILE_ERROR("Unable to create catch check block");
            }
        }
        for (int i = 0; i < clause_count; i++) {
            char body_label[64];
            snprintf(body_label, sizeof(body_label), "catch_body_%d_%d", id, i);
            info[i].body = irgen_create_block(builder, body_label);
            if (!info[i].body) {
                KRT_FREE(info);
                KRT_COMPILE_ERROR("Unable to create catch body block");
            }
            ASTNode* clause = clauses[i];
            info[i].scalar_token = TOKEN_EOF;
            info[i].class_root = -1;
            info[i].catch_all = 0;
            if (!clause) {
                info[i].catch_all = 1;
                continue;
            }
            const char* exception_type = clause->data.catch_clause.exception_type;
            if (!exception_type || !exception_type[0] || !strcmp(exception_type, "object")) {
                info[i].catch_all = 1;
            } else {
                KrtTokenType scalar = KrtTokenFromTypeName(exception_type);
                if (scalar != TOKEN_EOF && scalar != TOKEN_OBJECT) {
                    info[i].scalar_token = scalar;
                } else {
                    int root = KrtIrLayoutFindIndex(builder, exception_type);
                    if (root < 0) {
                        info[i].catch_all = 1;
                    } else {
                        info[i].class_root = root;
                    }
                }
            }
        }
        for (int i = 0; i < clause_count; i++) {
            KrtIrBlockSetCurrent(builder, info[i].check);
            if (!clauses[i] || info[i].catch_all) {
                KrtIrJump(builder, info[i].body);
                continue;
            }
            char tag_label[64];
            snprintf(tag_label, sizeof(tag_label), "catch_tag_%d_%d", id, i);
            KrtIRBasicBlock* tag_block = irgen_create_block(builder, tag_label);
            KrtIRValue present = KrtIrCompare(builder, KRT_IR_NE, exception, KrtIrInteger(0, TOKEN_INT64));
            KrtIrBranch(builder, present, tag_block, info[i + 1].check);
            KrtIrBlockSetCurrent(builder, tag_block);
            KrtIRValue exception_ptr = KrtIrCast(builder, exception, TOKEN_UINT64);
            KrtIRValue tag =
                KrtIrLoadPtrSized(builder, exception_ptr, -KRT_IRGEN_HEAP_HEADER_SIZE, KRT_IRGEN_POINTER_SIZE);
            if (info[i].class_root >= 0) {
                KrtIRValue matched = KrtIrImm(builder, 0);
                for (int k = 0; k < builder->layout_count; k++) {
                    if (!irgen_class_derives_from(builder, k, info[i].class_root)) {
                        continue;
                    }
                    KrtIRValue id_value = KrtIrInteger(irgen_class_tag(builder->layouts[k].class_name), TOKEN_INT64);
                    matched = KrtIrOr(builder, matched, KrtIrCompare(builder, KRT_IR_EQ, tag, id_value));
                }
                KrtIrBranch(builder, matched, info[i].body, info[i + 1].check);
            } else {
                KrtIRValue id_value = KrtIrInteger((KrtUInt128)irgen_builtin_tag(info[i].scalar_token), TOKEN_INT64);
                KrtIrBranch(builder, KrtIrCompare(builder, KRT_IR_EQ, tag, id_value), info[i].body, info[i + 1].check);
            }
        }
        KrtIrBlockSetCurrent(builder, info[clause_count].check);
        irgen_guard_run_cleanup(builder, cleanup);
        if (!irgen_guard_terminated(builder)) {
            KrtIRValue throw_args[1] = {exception};
            KrtIrCall(builder, "__krt_throw", throw_args, 1);
            KrtIrJump(builder, after);
        }
        for (int i = 0; i < clause_count; i++) {
            ASTNode* clause = clauses[i];
            if (!clause) {
                continue;
            }
            KrtIrBlockSetCurrent(builder, info[i].body);
            int catch_vt = builder->var_type_count;
            const char* name = clause->data.catch_clause.exception_var;
            if (name) {
                KrtIRValue catch_value = exception;
                KrtTokenType var_token = TOKEN_UINT64;
                if (info[i].scalar_token != TOKEN_EOF && info[i].scalar_token != TOKEN_OBJECT) {
                    KrtTokenType scalar = info[i].scalar_token;
                    int size = KrtTokenIntegerBits(scalar) > 64 ? 16 : KRT_IRGEN_POINTER_SIZE;
                    catch_value = KrtIrTyped(
                        builder, KrtIrLoadPtrSized(builder, KrtIrCast(builder, exception, TOKEN_UINT64), 0, size),
                        scalar == TOKEN_TYPE_STRING || scalar == TOKEN_STRING ? TOKEN_UINT64 : scalar);
                    var_token = scalar == TOKEN_STRING ? TOKEN_TYPE_STRING : scalar;
                } else {
                    catch_value = KrtIrCast(builder, exception, TOKEN_UINT64);
                }
                if (var_token == TOKEN_OBJECT) {
                    var_token = TOKEN_UINT64;
                }
                KrtIrVarTypePush(builder, name, (int)var_token, 0);
                const char* slot = KrtIrVarTypeResolveIRName(builder, name);
                KrtIrAlloc(builder, slot);
                KrtIrStore(builder, slot, catch_value);
            }
            if (clause->data.catch_clause.catch_block) {
                krt_ir_generate_block(builder, clause->data.catch_clause.catch_block);
            }
            KrtIrVarTypeTruncate(builder, catch_vt);
            if (!irgen_guard_terminated(builder)) {
                KrtIrJump(builder, after);
            }
        }
        KRT_FREE(info);
    }
    while (guard.exits) {
        KrtIrGuardExit* pending = guard.exits;
        guard.exits = pending->next;
        KrtIrBlockSetCurrent(builder, pending->cleanup);
        irgen_guard_cleanup(builder, cleanup);
        if (!irgen_guard_terminated(builder)) {
            irgen_exit_statement(builder, pending->target, pending->value);
        }
        KRT_FREE(pending);
    }
    KrtIrBlockSetCurrent(builder, after);
}
static void irgen_stmt_try_statement(KrtIRBuilder* builder, ASTNode* stmt) {
    ASTNode* cleanup = stmt->data.try_stmt.finally_clause;
    ASTNode** clauses = stmt->data.try_stmt.catch_clauses;
    int clause_count = stmt->data.try_stmt.catch_clause_count;
    if (cleanup && clauses && clause_count > 0) {
        /* The outer finally also protects the catch bodies. */
        ASTNode inner = *stmt;
        inner.data.try_stmt.finally_clause = NULL;
        irgen_guarded_body(builder, &inner, NULL, 0, cleanup->data.finally_clause.finally_block);
    } else {
        irgen_guarded_body(builder, stmt->data.try_stmt.try_block, clauses, clause_count,
                           cleanup ? cleanup->data.finally_clause.finally_block : NULL);
    }
}
/* The semantic pass records the resolved type on the node; the AST's declared
 * token is only a fallback for declarations that never went through it. */
static KrtTokenType irgen_var_declared_type(const ASTNode* stmt) {
    if (stmt->resolved_type.token || stmt->resolved_type.pointer_depth || stmt->resolved_type.function) {
        /* Pointers are stored as addresses, exactly as the old AST rewrite did. */
        return KrtSourceStorage(stmt->resolved_type);
    }
    return stmt->type == AST_STATIC_VARIABLE_DECLARATION ? stmt->data.static_variable_decl.type
                                                         : stmt->data.variable_decl.type;
}
static void irgen_stmt_variable_declaration(KrtIRBuilder* builder, ASTNode* stmt) {
    KrtIrVarTypePush(builder, stmt->data.variable_decl.name, (int)irgen_var_declared_type(stmt),
                     (stmt->data.variable_decl.is_array || stmt->data.variable_decl.array_size) ? 1 : 0);
    if ((stmt->data.variable_decl.is_array || stmt->data.variable_decl.array_size) && stmt->data.variable_decl.value &&
        !KrtIrArrayExprIsManaged(builder, stmt->data.variable_decl.value)) {
        /* The initializer is a view over caller memory, not a compiler-built
         * array, so there is no length header to bounds-check against. */
        KrtIrVarTypeMarkUnmanaged(builder, stmt->data.variable_decl.name);
    }
    const char* ir_slot = KrtIrVarTypeResolveIRName(builder, stmt->data.variable_decl.name);
    bool is_c_style_array = (stmt->data.variable_decl.array_size != NULL);
    bool is_array_literal =
        (stmt->data.variable_decl.value && stmt->data.variable_decl.value->type == AST_ARRAY_LITERAL);
    if (is_array_literal && stmt->data.variable_decl.is_array) {
        ASTNode* array = stmt->data.variable_decl.value;
        KrtIRValue pointer = irgen_typed_array_literal(builder, array, irgen_var_declared_type(stmt));
        KrtIrStore(builder, ir_slot, pointer);
        return;
    }
    const char* struct_name = irgen_struct_type_name(builder, irgen_decl_source_type(stmt));
    if (struct_name && !stmt->data.variable_decl.is_array && !is_c_style_array) {
        KrtIrAlloc(builder, ir_slot);
        if (stmt->data.variable_decl.value) {
            KrtIRValue raw = krt_ir_generate_expression(builder, stmt->data.variable_decl.value);
            KrtIRValue copy = irgen_clone_struct(builder, raw, struct_name);
            KrtIrStore(builder, ir_slot, copy);
        } else {
            KrtIrStore(builder, ir_slot, irgen_allocate_struct_object(builder, struct_name));
        }
        return;
    }
    if (is_c_style_array) {
        KrtIrAlloc(builder, ir_slot);
        KrtIRValue ptr =
            irgen_allocate_array(builder, stmt->data.variable_decl.array_size, irgen_var_declared_type(stmt));
        KrtIrStore(builder, ir_slot, ptr);
    } else {
        KrtIrAlloc(builder, ir_slot);
        if (stmt->data.variable_decl.value) {
            KrtIRValue init_val =
                irgen_value_for_source_type(builder, stmt->data.variable_decl.value, irgen_decl_source_type(stmt));
            KrtIrStore(builder, ir_slot, init_val);
        } else if (!stmt->data.variable_decl.is_array && KrtSourceIsPointer(stmt->resolved_type) &&
                   stmt->resolved_type.nullable) {
            /* Alloc reserves a slot without clearing it. Initialize on each
             * entry, including locals allocated to reused registers. */
            KrtIrStore(builder, ir_slot, KrtIrImm(builder, 0));
        }
    }
    return;
}
static bool irgen_static_variable(KrtIRBuilder* builder, ASTNode* stmt, bool initialize) {
    const char* name = stmt->data.static_variable_decl.name;
    const char* owner = krt_ir_current_class_context(builder);
    char* mangled = owner ? krt_ir_mangle_static_member(owner, name) : NULL;
    const char* slot = mangled ? mangled : name;
    bool array = stmt->data.static_variable_decl.is_array;
    ASTNode* init = stmt->data.static_variable_decl.value;
    ASTNode* size = stmt->data.static_variable_decl.array_size;
    KrtSourceType decl_type = irgen_decl_source_type(stmt);
    const char* struct_name = irgen_struct_type_name(builder, decl_type);
    KrtTokenType type = irgen_var_declared_type(stmt);
    KrtIRGlobal* global = KrtIrModuleFindGlobal(builder->module, slot);
    if (!global) {
        global = KrtIrModuleAddGlobal(builder, slot, array ? TOKEN_INT64 : type);
        if (global && array) {
            /* The slot holds an address. Loads still need the declared element width. */
            KrtIrVarTypePush(builder, slot, type, 1);
            if (init && !KrtIrArrayExprIsManaged(builder, init)) {
                KrtIrVarTypeMarkUnmanaged(builder, slot);
            }
        }
    }
    KRT_IRGEN_SAFE_FREE(mangled);
    if (!global || global->has_initializer || ((!init || init->type == AST_NULL) && !size && !struct_name)) {
        return false;
    }
    KrtIRValue value = {0};
    if (!initialize) {
        if (array || struct_name || !irgen_numeric_constant(init, &value)) {
            return true;
        }
        value = irgen_constant_cast(value, global->type);
        if (value.type == KRT_IR_VALUE_IMM_F) {
            KrtIrModuleSetGlobalNumberInitializer(global, value.data.imm);
        } else {
            global->has_initializer = 1;
            global->is_integer_initializer = true;
            global->init_integer = value.data.integer;
        }
        return false;
    }
    /* Generating the expression can grow the module's global table. */
    const char* storage = global->name;
    if (struct_name) {
        if (init) {
            KrtIRValue raw = krt_ir_generate_expression(builder, init);
            value = irgen_clone_struct(builder, raw, struct_name);
        } else {
            value = irgen_allocate_struct_object(builder, struct_name);
        }
    } else if (array && init && init->type == AST_ARRAY_LITERAL) {
        value = irgen_typed_array_literal(builder, init, type);
    } else if (array && !init) {
        value = irgen_allocate_array(builder, size, type);
    } else {
        value = irgen_value_for_source_type(builder, init, decl_type);
    }
    KrtIrStore(builder, storage, value);
    return false;
}
static void irgen_local_static_variable(KrtIRBuilder* builder, ASTNode* stmt) {
    const char* name = stmt->data.static_variable_decl.name;
    if (!name) {
        return;
    }
    KrtSourceType decl_type = irgen_decl_source_type(stmt);
    KrtTokenType type = irgen_var_declared_type(stmt);
    bool array = stmt->data.static_variable_decl.is_array || stmt->data.static_variable_decl.array_size != NULL;
    ASTNode* init = stmt->data.static_variable_decl.value;
    ASTNode* size = stmt->data.static_variable_decl.array_size;
    const char* struct_name = irgen_struct_type_name(builder, decl_type);
    char global_name[64];
    snprintf(global_name, sizeof(global_name), "__krt_lstatic_%d", builder->label_counter++);
    KrtTokenType global_type =
        (array || struct_name || KrtSourceIsPointer(decl_type) || decl_type.token == TOKEN_OBJECT ||
         decl_type.token == TOKEN_TYPE_STRING || decl_type.token == TOKEN_STRING ||
         decl_type.token == TOKEN_IDENTIFIER || decl_type.token == TOKEN_FN)
            ? TOKEN_INT64
            : type;
    KrtIRGlobal* global = KrtIrModuleAddGlobal(builder, global_name, global_type);
    if (!global) {
        KRT_COMPILE_ERROR("Unable to create local static variable '%s'", name);
    }
    KrtIrVarTypeBindGlobal(builder, name, global, type, array ? 1 : 0);
    if (array && init && !KrtIrArrayExprIsManaged(builder, init)) {
        KrtIrVarTypeMarkUnmanaged(builder, name);
    }
    bool needs_init = init != NULL || (array && size != NULL) || struct_name != NULL;
    if (!needs_init || (init && init->type == AST_NULL && !array && !struct_name)) {
        return;
    }
    char ready_name[96];
    snprintf(ready_name, sizeof(ready_name), "%s.ready", global_name);
    irgen_ensure_global(builder, ready_name);
    KrtIRBasicBlock* init_block = irgen_create_blockf(builder, "lstatic_init");
    KrtIRBasicBlock* done_block = irgen_create_blockf(builder, "lstatic_done");
    KrtIrBranch(builder, KrtIrLoad(builder, ready_name), done_block, init_block);
    KrtIrBlockSetCurrent(builder, init_block);
    KrtIrStore(builder, ready_name, KRT_IMM_ONE(builder));
    KrtIRValue value = {0};
    if (struct_name) {
        if (init) {
            KrtIRValue raw = krt_ir_generate_expression(builder, init);
            value = irgen_clone_struct(builder, raw, struct_name);
        } else {
            value = irgen_allocate_struct_object(builder, struct_name);
        }
    } else if (array) {
        if (init && init->type == AST_ARRAY_LITERAL) {
            value = irgen_typed_array_literal(builder, init, type);
        } else if (init) {
            value = krt_ir_generate_expression(builder, init);
        } else {
            value = irgen_allocate_array(builder, size, type);
        }
    } else if (init) {
        value = irgen_value_for_source_type(builder, init, decl_type);
    }
    KrtIrStore(builder, global_name, value);
    KrtIrJump(builder, done_block);
    KrtIrBlockSetCurrent(builder, done_block);
} /* A bare field name denotes the class's storage even when a top-level
 * array has the same name. Preserve element widths for indexing as well. */
static void irgen_bind_static_fields(KrtIRBuilder* builder, ASTNode* body) {
    if (!body || body->type != AST_BLOCK || !body->data.block.statements) {
        return;
    }
    const char* owner = krt_ir_current_class_context(builder);
    for (int i = 0; i < body->data.block.statement_count; ++i) {
        ASTNode* member = body->data.block.statements[i];
        if (member && member->type == AST_ACCESS_MODIFIER) {
            member = member->data.access_modifier.member;
        }
        if (!member || member->type != AST_STATIC_VARIABLE_DECLARATION) {
            continue;
        }
        const char* name = member->data.static_variable_decl.name;
        char* slot = krt_ir_mangle_static_member(owner, name);
        KrtIRGlobal* global = KrtIrModuleFindGlobal(builder->module, slot);
        KRT_IRGEN_SAFE_FREE(slot);
        if (global) {
            KrtIrVarTypeBindGlobal(builder, name, global, irgen_var_declared_type(member),
                                   member->data.static_variable_decl.is_array);
        }
    }
}
/* Register storage before lowering any function body. If any initializer
 * requires code, revisit the same declarations in source order at startup. */
static bool irgen_visit_statics(KrtIRBuilder* builder, ASTNode* node, bool initialize) {
    if (!node) {
        return false;
    }
    bool pending = false;
    switch (node->type) {
    case AST_PROGRAM:
    case AST_BLOCK:
        for (int i = 0; node->data.block.statements && i < node->data.block.statement_count; ++i) {
            pending |= irgen_visit_statics(builder, node->data.block.statements[i], initialize);
        }
        break;
    case AST_ACCESS_MODIFIER:
        return irgen_visit_statics(builder, node->data.access_modifier.member, initialize);
    case AST_NAMESPACE_DECLARATION:
        if (!node->data.namespace_decl.name) {
            return irgen_visit_statics(builder, node->data.namespace_decl.body, initialize);
        }
        krt_ir_push_namespace_context(builder, node->data.namespace_decl.name);
        pending = irgen_visit_statics(builder, node->data.namespace_decl.body, initialize);
        krt_ir_pop_namespace_context(builder);
        break;
    case AST_CLASS_DECLARATION: {
        int saved_types = builder->var_type_count;
        krt_ir_push_class_context(builder, node->data.class_decl.name);
        if (initialize) {
            irgen_bind_static_fields(builder, node->data.class_decl.body);
        }
        pending = irgen_visit_statics(builder, node->data.class_decl.body, initialize);
        if (initialize) {
            KrtIrVarTypeTruncate(builder, saved_types);
        }
        krt_ir_pop_class_context(builder);
        break;
    }
    case AST_STATIC_VARIABLE_DECLARATION:
        return irgen_static_variable(builder, node, initialize);
    default:
        break;
    }
    return pending;
}
/* A separate function prevents main's parameters from shadowing statics.
 * Set the guard before calling user code, including a recursive main. */
static void irgen_initialize_statics(KrtIRBuilder* builder) {
    ASTNode* program = builder->initializer_program;
    if (!program) {
        return;
    }
    builder->initializer_program = NULL;
    KrtIRFunction* main_function = builder->current_function;
    KrtIRBasicBlock* main_block = builder->current_block;
    int saved_types = builder->var_type_count;
    const char* guard = ".krt.globals.ready";
    const char* name = ".krt.globals.init";
    KrtIRFunction* function = irgen_create_function(builder, name, NULL, 0, TOKEN_VOID);
    irgen_ensure_global(builder, guard);
    irgen_set_function_entry(builder, function);
    KrtIRBasicBlock* initialize = irgen_create_block(builder, "initialize");
    KrtIRBasicBlock* done = irgen_create_block(builder, "done");
    KrtIrBranch(builder, KrtIrLoad(builder, guard), done, initialize);
    KrtIrBlockSetCurrent(builder, initialize);
    KrtIrStore(builder, guard, KRT_IMM_ONE(builder));
    irgen_visit_statics(builder, program, true);
    KrtIrJump(builder, done);
    KrtIrBlockSetCurrent(builder, done);
    KrtIrReturn(builder, void_val_return());
    builder->current_function = main_function;
    KrtIrBlockSetCurrent(builder, main_block);
    KrtIrVarTypeTruncate(builder, saved_types);
    KrtIrCall(builder, name, NULL, 0);
}
static void irgen_stmt_function_declaration(KrtIRBuilder* builder, ASTNode* stmt) {
    if (!stmt->data.function_decl.body) {
        return;
    }
    KrtIRParam* params = NULL;
    int pc = stmt->data.function_decl.parameter_count;
    if (pc > 0) {
        params = (KrtIRParam*)KRT_CALLOC(pc, sizeof(KrtIRParam));
        if (params) {
            for (int i = 0; i < pc; i++) {
                params[i].name = stmt->data.function_decl.parameters[i];
                params[i].type = stmt->function_type ? KrtSourceAbiStorage(stmt->function_type->parameters[i])
                                                     : stmt->data.function_decl.parameter_types[i];
                params[i].is_array =
                    stmt->data.function_decl.parameter_is_array && stmt->data.function_decl.parameter_is_array[i];
            }
        }
    }
    int ns_count = 0;
    const char** ns_path = krt_ir_get_namespace_path(builder, &ns_count);
    char* mangled_name = NULL;
    if (!irgen_is_entry_name(stmt->data.function_decl.name)) {
        mangled_name =
            name_mangle_function(ns_path, stmt->data.function_decl.name, stmt->data.function_decl.parameter_types,
                                 stmt->data.function_decl.parameter_count);
    }
    KRT_IRGEN_SAFE_FREE(ns_path);
    const char* func_name = mangled_name ? mangled_name : stmt->data.function_decl.name;
    KrtIRFunction* func = irgen_create_function(builder, func_name, params, stmt->data.function_decl.parameter_count,
                                                KrtIrFunctionDeclReturnType(stmt));
    if (strcmp(stmt->data.function_decl.name, "main") == 0) {
        builder->module->main_function = func;
    }
    KrtIRFunction* saved_func = builder->current_function;
    KrtIRBasicBlock* saved_block = builder->current_block;
    irgen_set_function_entry(builder, func);
    KRT_IRGEN_SAFE_FREE(params);
    if (func == builder->module->main_function) {
        irgen_initialize_statics(builder);
    }
    int vt_saved = builder->var_type_count;
    for (int pi = 0; pi < stmt->data.function_decl.parameter_count; pi++) {
        KrtTokenType ptype =
            stmt->function_type
                ? KrtSourceStorage(stmt->function_type->parameters[pi])
                : (stmt->data.function_decl.parameter_types ? stmt->data.function_decl.parameter_types[pi] : TOKEN_EOF);
        bool parr = stmt->function_type ? stmt->function_type->parameters[pi].is_array_parameter
                                        : (stmt->data.function_decl.parameter_is_array &&
                                           stmt->data.function_decl.parameter_is_array[pi]);
        KrtIrVarTypePushParameter(builder, stmt->data.function_decl.parameters[pi], (int)ptype, parr);
    }
    krt_ir_generate_block(builder, stmt->data.function_decl.body);
    if (!krt_ir_check_has_return(stmt->data.function_decl.body)) {
        KrtIrReturn(builder, KRT_IMM_ZERO(builder));
    }
    builder->current_function = saved_func;
    builder->current_block = saved_block;
    KrtIrVarTypeTruncate(builder, vt_saved);
    KRT_IRGEN_SAFE_FREE(mangled_name);
    return;
}
static void irgen_stmt_class_declaration(KrtIRBuilder* builder, ASTNode* stmt) {
    if (!stmt->data.class_decl.name) {
        return;
    }
    KrtIRFunction* saved_func = builder->current_function;
    KrtIRBasicBlock* saved_block = builder->current_block;
    int saved_types = builder->var_type_count;
    krt_ir_push_class_context(builder, stmt->data.class_decl.name);
    ASTNode* body = stmt->data.class_decl.body;
    irgen_bind_static_fields(builder, body);
    if (body) {
        if (body->type == AST_BLOCK) {
            for (int i = 0; i < body->data.block.statement_count; i++) {
                ASTNode* member = body->data.block.statements[i];
                if (!member) {
                    continue;
                }
                if (member->type == AST_ACCESS_MODIFIER) {
                    member = member->data.access_modifier.member;
                    if (!member) {
                        continue;
                    }
                }
                KrtIRFunction* member_saved_func = builder->current_function;
                KrtIRBasicBlock* member_saved_block = builder->current_block;
                int member_saved_types = builder->var_type_count;
                if (member->type == AST_FUNCTION_DECLARATION && !member->data.function_decl.body) {
                    continue;
                }
                if (member->type == AST_STATIC_FUNCTION_DECLARATION) {
                    krt_ir_generate_statement(builder, member);
                } else if (member->type == AST_FUNCTION_DECLARATION) {
                    KrtIRParam* params = NULL;
                    int pc = member->data.function_decl.parameter_count;
                    if (pc >= 0) {
                        params = (KrtIRParam*)KRT_CALLOC((pc + 1), sizeof(KrtIRParam));
                        if (params) {
                            params[0].name = "this";
                            params[0].type = TOKEN_UINT64;
                            for (int j = 0; j < pc; j++) {
                                params[j + 1].name = member->data.function_decl.parameters[j];
                                params[j + 1].type = member->function_type
                                                         ? KrtSourceAbiStorage(member->function_type->parameters[j])
                                                         : member->data.function_decl.parameter_types[j];
                                params[j + 1].is_array = member->function_type
                                                             ? member->function_type->parameters[j].is_array_parameter
                                                             : (member->data.function_decl.parameter_is_array &&
                                                                member->data.function_decl.parameter_is_array[j]);
                            }
                        }
                    }
                    const char* base_name = member->data.function_decl.name;
                    int is_ctor = (base_name && strcmp(base_name, stmt->data.class_decl.name) == 0);
                    char* mangled = NULL;
                    if (is_ctor) {
                        mangled = name_mangle_constructor(stmt->data.class_decl.name, pc);
                    } else {
                        mangled = krt_ir_mangle_class_method_name(stmt->data.class_decl.name, base_name,
                                                                  member->data.function_decl.parameter_types, pc);
                    }
                    if (!mangled) {
                        KRT_IRGEN_FREE(params);
                        builder->current_function = member_saved_func;
                        builder->current_block = member_saved_block;
                        KrtIrVarTypeTruncate(builder, member_saved_types);
                        continue;
                    }
                    KrtIRFunction* func =
                        irgen_create_function(builder, mangled, params, pc + 1, KrtIrFunctionDeclReturnType(member));
                    irgen_set_function_entry(builder, func);
                    KRT_IRGEN_FREE(params);
                    for (int j = 0; j < pc; j++) {
                        KrtTokenType ptype = member->function_type
                                                 ? KrtSourceStorage(member->function_type->parameters[j])
                                                 : (member->data.function_decl.parameter_types
                                                        ? member->data.function_decl.parameter_types[j]
                                                        : TOKEN_EOF);
                        bool parr = member->function_type ? member->function_type->parameters[j].is_array_parameter
                                                          : (member->data.function_decl.parameter_is_array &&
                                                             member->data.function_decl.parameter_is_array[j]);
                        KrtIrVarTypePushParameter(builder, member->data.function_decl.parameters[j], (int)ptype, parr);
                    }
                    /* ': base(args)' runs the base constructor first, like C#.
                     * Only constructors carry it; read the base name from the
                     * class declaration because layouts are resolved later. */
                    if (is_ctor && member->data.function_decl.base_initializer) {
                        int layout_index = KrtIrLayoutFindIndex(builder, stmt->data.class_decl.name);
                        const ASTNode* class_node =
                            layout_index >= 0 ? builder->layouts[layout_index].declaration : NULL;
                        const ASTNode* base_node =
                            class_node ? class_node->data.class_decl.base_class : NULL;
                        if (base_node && base_node->type == AST_IDENTIFIER) {
                            const char* base_name = base_node->data.identifier_name;
                            ASTNode* initializer = member->data.function_decl.base_initializer;
                            int base_arg_count = initializer->data.array_literal.element_count;
                            char* base_constructor = name_mangle_constructor(base_name, base_arg_count);
                            if (base_constructor) {
                                KrtIRValue* base_args = KRT_IRGEN_ALLOC_ARGS(base_arg_count + 1);
                                if (base_args) {
                                    KRT_IRGEN_SET_ARG(base_args, 0, KrtIrArg(builder, 0));
                                    for (int ai = 0; ai < base_arg_count; ai++) {
                                        KRT_IRGEN_SET_ARG(
                                            base_args, ai + 1,
                                            krt_ir_generate_expression(
                                                builder, initializer->data.array_literal.elements[ai]));
                                    }
                                    KrtIrCall(builder, base_constructor, base_args, base_arg_count + 1);
                                    KRT_IRGEN_FREE(base_args);
                                }
                                KRT_IRGEN_FREE(base_constructor);
                            }
                        }
                    }
                    krt_ir_generate_block(builder, member->data.function_decl.body);
                    KrtIrVarTypeTruncate(builder, member_saved_types);
                    int has_return = krt_ir_check_has_return(member->data.function_decl.body);
                    if (!has_return) {
                        KrtIrReturn(builder, KRT_IMM_ZERO(builder));
                    }
                    KRT_IRGEN_FREE(mangled);
                } else if (member->type == AST_STATIC_VARIABLE_DECLARATION) {
                    irgen_static_variable(builder, member, false);
                } else if (member->type == AST_CLASS_DECLARATION) {
                    krt_ir_generate_statement(builder, member);
                }
                builder->current_function = member_saved_func;
                builder->current_block = member_saved_block;
                KrtIrVarTypeTruncate(builder, member_saved_types);
            }
        } else {
            ASTNode* member = body;
            if (member->type == AST_ACCESS_MODIFIER) {
                member = member->data.access_modifier.member;
            }
            if (member && member->type == AST_STATIC_FUNCTION_DECLARATION) {
                krt_ir_generate_statement(builder, member);
            } else if (member && member->type == AST_FUNCTION_DECLARATION) {
            } else if (member && member->type == AST_STATIC_VARIABLE_DECLARATION) {
                irgen_static_variable(builder, member, false);
            }
        }
    }
    KrtIrVarTypeTruncate(builder, saved_types);
    krt_ir_pop_class_context(builder);
    builder->current_function = saved_func;
    builder->current_block = saved_block;
    return;
}
static void irgen_stmt_namespace_declaration(KrtIRBuilder* builder, ASTNode* stmt) {
    const char* namespace_name = stmt->data.namespace_decl.name;
    if (namespace_name) {
        krt_ir_push_namespace_context(builder, namespace_name);
        if (stmt->data.namespace_decl.body) {
            if (stmt->data.namespace_decl.body->type == AST_BLOCK) {
                for (int i = 0; i < stmt->data.namespace_decl.body->data.block.statement_count; i++) {
                    ASTNode* s = stmt->data.namespace_decl.body->data.block.statements[i];
                    krt_ir_generate_statement(builder, s);
                }
            } else {
                krt_ir_generate_statement(builder, stmt->data.namespace_decl.body);
            }
        }
        krt_ir_pop_namespace_context(builder);
    }
    return;
}
static void irgen_stmt_static_function_declaration(KrtIRBuilder* builder, ASTNode* stmt) {
    if (!stmt->data.static_function_decl.body) {
        return;
    }
    KrtIRParam* params = NULL;
    int pc = stmt->data.static_function_decl.parameter_count;
    if (pc > 0) {
        params = (KrtIRParam*)KRT_CALLOC(pc, sizeof(KrtIRParam));
        if (params) {
            for (int i = 0; i < pc; i++) {
                params[i].name = stmt->data.static_function_decl.parameters[i];
                params[i].type = stmt->function_type ? KrtSourceAbiStorage(stmt->function_type->parameters[i])
                                                     : stmt->data.static_function_decl.parameter_types[i];
                params[i].is_array = stmt->data.static_function_decl.parameter_is_array &&
                                     stmt->data.static_function_decl.parameter_is_array[i];
            }
        }
    }
    const char* current_class = krt_ir_current_class_context(builder);
    char* mangled_name = NULL;
    const char* function_name = stmt->data.static_function_decl.name;
    if (current_class) {
        mangled_name = krt_ir_mangle_class_method_name(current_class, function_name,
                                                       stmt->data.static_function_decl.parameter_types,
                                                       stmt->data.static_function_decl.parameter_count);
    } else if (!irgen_is_entry_name(function_name)) {
        const char** ns_path = krt_ir_get_namespace_path(builder, NULL);
        mangled_name =
            name_mangle_function(ns_path, function_name, stmt->data.static_function_decl.parameter_types, pc);
        KRT_FREE(ns_path);
    }
    if (mangled_name) {
        function_name = mangled_name;
    }
    KrtIRFunction* func =
        irgen_create_function(builder, function_name, params, stmt->data.static_function_decl.parameter_count,
                              KrtIrFunctionDeclReturnType(stmt));
    KrtIRFunction* saved_func = builder->current_function;
    KrtIRBasicBlock* saved_block = builder->current_block;
    irgen_set_function_entry(builder, func);
    KRT_IRGEN_SAFE_FREE(params);
    if (strcmp(function_name, "main") == 0) {
        builder->module->main_function = func;
        irgen_initialize_statics(builder);
    }
    int saved_var_type_count = builder->var_type_count;
    for (int i = 0; i < pc; i++) {
        KrtTokenType ptype = stmt->function_type ? KrtSourceStorage(stmt->function_type->parameters[i])
                                                 : (stmt->data.static_function_decl.parameter_types
                                                        ? stmt->data.static_function_decl.parameter_types[i]
                                                        : TOKEN_EOF);
        bool parr = stmt->function_type ? stmt->function_type->parameters[i].is_array_parameter
                                        : (stmt->data.static_function_decl.parameter_is_array &&
                                           stmt->data.static_function_decl.parameter_is_array[i]);
        KrtIrVarTypePushParameter(builder, stmt->data.static_function_decl.parameters[i], (int)ptype, parr);
    }
    krt_ir_generate_block(builder, stmt->data.static_function_decl.body);
    if (!krt_ir_check_has_return(stmt->data.static_function_decl.body)) {
        KrtIrReturn(builder, KRT_IMM_ZERO(builder));
    }
    builder->current_function = saved_func;
    builder->current_block = saved_block;
    KrtIrVarTypeTruncate(builder, saved_var_type_count);
    KRT_IRGEN_SAFE_FREE(mangled_name);
    return;
}
static void krt_ir_generate_statement(KrtIRBuilder* builder, ASTNode* stmt) {
    if (!stmt) {
        return;
    }
    if (stmt->is_ref_binding && (stmt->type == AST_ASSIGNMENT || stmt->type == AST_COMPOUND_ASSIGNMENT)) {
        ASTNode target = {.type = AST_IDENTIFIER, .resolved_type = stmt->resolved_type, .is_ref_binding = true};
        target.data.identifier_name =
            stmt->type == AST_ASSIGNMENT ? stmt->data.assignment.name : stmt->data.compound_assignment.name;
        ASTNode address = {.type = AST_ADDRESS_OF};
        address.data.address_of.operand = &target;
        ASTNode store = {.type = AST_POINTER_ASSIGNMENT, .resolved_type = stmt->resolved_type};
        store.data.pointer_assignment.pointer = &address;
        store.data.pointer_assignment.value =
            stmt->type == AST_ASSIGNMENT ? stmt->data.assignment.value : stmt->data.compound_assignment.value;
        store.data.pointer_assignment.operator =
            stmt->type == AST_ASSIGNMENT ? TOKEN_ASSIGN : stmt->data.compound_assignment.operator;
        krt_ir_generate_expression(builder, &store);
        return;
    }
    switch (stmt->type) {
    case AST_ASSIGNMENT:
        return irgen_stmt_assignment(builder, stmt);
        break;
    case AST_COMPOUND_ASSIGNMENT:
        return irgen_stmt_compound_assignment(builder, stmt);
        break;
    case AST_ARRAY_COMPOUND_ASSIGNMENT: {
        ASTNode access = {.type = AST_ARRAY_ACCESS};
        access.data.array_access.array = stmt->data.array_compound_assignment.array;
        access.data.array_access.index = stmt->data.array_compound_assignment.index;
        ASTNode address = {.type = AST_ADDRESS_OF};
        address.data.address_of.operand = &access;
        ASTNode store = {.type = AST_POINTER_ASSIGNMENT, .resolved_type = stmt->resolved_type};
        store.resolved_type.is_array = false;
        store.resolved_type.is_array_parameter = false;
        if (!store.resolved_type.token) {
            store.resolved_type.token = irgen_array_element_type(builder, access.data.array_access.array);
        }
        store.data.pointer_assignment.pointer = &address;
        store.data.pointer_assignment.value = stmt->data.array_compound_assignment.value;
        store.data.pointer_assignment.operator = stmt->data.array_compound_assignment.operator;
        krt_ir_generate_expression(builder, &store);
        return;
    }
    case AST_ARRAY_ASSIGNMENT:
        return irgen_stmt_array_assignment(builder, stmt);
        break;
    case AST_RETURN_STATEMENT: {
        if (!builder->current_function) {
            KRT_COMPILE_ERROR("return statement is only allowed inside a function");
        }
        ASTNode* value_expr = stmt->data.return_stmt.value;
        KrtIRValue result = KRT_IMM_ZERO(builder);
        if (value_expr) {
            KrtIRValue raw = krt_ir_generate_expression(builder, value_expr);
            if (builder->current_function->return_type == TOKEN_OBJECT) {
                result = irgen_box_for_object(builder, value_expr, raw);
            } else {
                const char* struct_name = irgen_struct_type_name(builder, value_expr->resolved_type);
                result = struct_name ? irgen_clone_struct(builder, raw, struct_name) : raw;
                KrtTokenType ret_type = builder->current_function->return_type;
                if (ret_type == TOKEN_BOOL || ret_type == TOKEN_CHAR) {
                    result = irgen_cast_scalar_value(builder, result, ret_type);
                }
            }
        }
        irgen_exit_statement(builder, NULL, result);
        break;
    }
    case AST_IF_STATEMENT:
        return irgen_stmt_if_statement(builder, stmt);
        break;
    case AST_CASE_CLAUSE: {
        for (int ci = 0; ci < stmt->data.case_clause.statement_count; ci++) {
            krt_ir_generate_statement(builder, stmt->data.case_clause.statements[ci]);
        }
        return;
    }
    case AST_WHILE_STATEMENT:
        return irgen_stmt_while_statement(builder, stmt);
    case AST_DO_WHILE_STATEMENT:
        return irgen_stmt_do_while_statement(builder, stmt);
        break;
    case AST_FOR_STATEMENT:
        return irgen_stmt_for_statement(builder, stmt);
        break;
    case AST_FOREACH_STATEMENT:
        return irgen_stmt_foreach_statement(builder, stmt);
        break;
    case AST_PRINT_STATEMENT:
        KRT_COMPILE_ERROR("print statements are not supported; use Console.Write");
        break;
    case AST_CALL:
        krt_ir_generate_expression(builder, stmt);
        break;
    case AST_BLOCK:
        krt_ir_generate_block(builder, stmt);
        break;
    case AST_POINT_BLOCK:
        krt_ir_generate_block(builder, stmt->data.point_block.body);
        break;
    case AST_SWITCH_STATEMENT:
        return irgen_stmt_switch_statement(builder, stmt);
        break;
    case AST_BREAK_STATEMENT:
        return irgen_stmt_break_statement(builder, stmt);
        break;
    case AST_CONTINUE_STATEMENT:
        return irgen_stmt_continue_statement(builder, stmt);
        break;
    case AST_DELETE_STATEMENT:
        return irgen_stmt_delete_statement(builder, stmt);
        break;
    case AST_FIXED_STATEMENT:
        return irgen_stmt_fixed_statement(builder, stmt);
        break;
    case AST_THROW_STATEMENT:
        return irgen_stmt_throw_statement(builder, stmt);
        break;
    case AST_TRY_STATEMENT:
        return irgen_stmt_try_statement(builder, stmt);
        break;
    case AST_VARIABLE_DECLARATION:
        return irgen_stmt_variable_declaration(builder, stmt);
        break;
    case AST_STATIC_VARIABLE_DECLARATION:
        if (builder->current_function) {
            irgen_local_static_variable(builder, stmt);
        } else {
            irgen_static_variable(builder, stmt, false);
        }
        return;
    case AST_FUNCTION_DECLARATION:
        return irgen_stmt_function_declaration(builder, stmt);
        break;
    case AST_CLASS_DECLARATION:
        return irgen_stmt_class_declaration(builder, stmt);
        break;
    case AST_NAMESPACE_DECLARATION:
        return irgen_stmt_namespace_declaration(builder, stmt);
        break;
    case AST_STATIC_FUNCTION_DECLARATION:
        return irgen_stmt_static_function_declaration(builder, stmt);
        break;
    default:
        krt_ir_generate_expression(builder, stmt);
        return;
    }
}
static int krt_ir_check_has_return(ASTNode* node) {
    if (!node) {
        return 0;
    }
    switch (node->type) {
    case AST_RETURN_STATEMENT:
        return 1;
    case AST_BLOCK:
        for (int i = 0; i < node->data.block.statement_count; i++) {
            if (krt_ir_check_has_return(node->data.block.statements[i])) {
                return 1;
            }
        }
        return 0;
    case AST_POINT_BLOCK:
        return krt_ir_check_has_return(node->data.point_block.body);
    case AST_IF_STATEMENT:
        return node->data.if_stmt.else_branch && krt_ir_check_has_return(node->data.if_stmt.then_branch) &&
               krt_ir_check_has_return(node->data.if_stmt.else_branch);
    case AST_WHILE_STATEMENT:
    case AST_DO_WHILE_STATEMENT:
    case AST_FOR_STATEMENT:
    case AST_FOREACH_STATEMENT:
        return 0;
    default:
        return 0;
    }
}

static void krt_ir_generate_block(KrtIRBuilder* builder, ASTNode* block) {
    if (!block || block->type != AST_BLOCK) {
        return;
    }
    int vt_saved = builder->var_type_count;
    for (int i = 0; i < block->data.block.statement_count; i++) {
        ASTNode* stmt = block->data.block.statements[i];
        if (stmt) {
            krt_ir_generate_statement(builder, stmt);
        }
    }
    KrtIrVarTypeTruncate(builder, vt_saved);
}

static void irgen_declare_functions(KrtIRBuilder* builder, ASTNode* ast) {
    KrtIRFunction* allocate = NULL;
    KrtIRFunction* release = NULL;
    for (int i = 0; i < ast->data.block.statement_count; i++) {
        ASTNode* stmt = ast->data.block.statements[i];
        if (!stmt || stmt->type != AST_FUNCTION_DECLARATION || !stmt->data.function_decl.body) {
            continue;
        }
        int count = stmt->data.function_decl.parameter_count;
        KrtIRParam* params = count > 0 ? (KrtIRParam*)KRT_CALLOC(count, sizeof(KrtIRParam)) : NULL;
        if (count > 0 && !params) {
            KRT_COMPILE_ERROR("Unable to allocate parameters for function '%s'", stmt->data.function_decl.name);
        }
        for (int j = 0; j < count; j++) {
            params[j].name = stmt->data.function_decl.parameters[j];
            params[j].type = stmt->function_type ? KrtSourceAbiStorage(stmt->function_type->parameters[j])
                                                 : stmt->data.function_decl.parameter_types[j];
            params[j].is_array =
                stmt->data.function_decl.parameter_is_array && stmt->data.function_decl.parameter_is_array[j];
        }
        const char* name = stmt->data.function_decl.name;
        int ns_count = 0;
        const char** ns_path = krt_ir_get_namespace_path(builder, &ns_count);
        char* mangled = irgen_is_entry_name(name)
                            ? NULL
                            : name_mangle_function(ns_path, name, stmt->data.function_decl.parameter_types, count);
        KRT_FREE(ns_path);
        KrtIRFunction* function =
            irgen_create_function(builder, mangled ? mangled : name, params, count, KrtIrFunctionDeclReturnType(stmt));
        // The single-module Linux seed supplies both reserved runtime hooks.
        // Resolve them as a pair before lowering any body, including handlers.
        if (ast->type == AST_PROGRAM && ns_count == 0 && count == 1 && params[0].type == TOKEN_INT64 &&
            !params[0].is_array && stmt->data.function_decl.parameter_types[0] == TOKEN_INT64) {
            if (!strcmp(name, "__krt_seed_allocate") && stmt->data.function_decl.return_type == TOKEN_INT64) {
                allocate = function;
            } else if (!strcmp(name, "__krt_seed_release") && stmt->data.function_decl.return_type == TOKEN_VOID) {
                release = function;
            }
        }
        KRT_FREE(mangled);
        KRT_FREE(params);
    }
    if (allocate && release) {
        builder->seed_allocate = allocate;
        builder->seed_release = release;
    }
}

static void irgen_validate_top_level(KrtIRBuilder* builder, ASTNode* node) {
    if (!node) {
        return;
    }
    if (node->type == AST_PROGRAM || node->type == AST_BLOCK) {
        for (int i = 0; i < node->data.block.statement_count; i++) {
            ASTNode* stmt = node->data.block.statements[i];
            if (!stmt) {
                continue;
            }
            switch (stmt->type) {
            case AST_FUNCTION_DECLARATION:
            case AST_STATIC_FUNCTION_DECLARATION:
            case AST_CLASS_DECLARATION:
            case AST_VARIABLE_DECLARATION:
            case AST_STATIC_VARIABLE_DECLARATION:
            case AST_TEMPLATE_DECLARATION:
            case AST_USING_DIRECTIVE:
            case AST_NAMESPACE_IMPORT:
            case AST_DELEGATE_DECLARATION:
            case AST_ATTRIBUTE:
            case AST_ATTRIBUTE_LIST:
            case AST_ASYNC_FUNCTION:
            case AST_OPERATOR_OVERLOAD:
                break;
            case AST_ACCESS_MODIFIER:
                irgen_validate_top_level(builder, stmt->data.access_modifier.member);
                break;
            case AST_NAMESPACE_DECLARATION:
                irgen_validate_top_level(builder, stmt->data.namespace_decl.body);
                break;
            case AST_BLOCK:
                irgen_validate_top_level(builder, stmt);
                break;
            default:
                KRT_COMPILE_ERROR("Top-level executable statements are not supported; move statements into a function "
                                  "such as 'int main()'");
            }
        }
        return;
    }
    if (node->type == AST_NAMESPACE_DECLARATION) {
        irgen_validate_top_level(builder, node->data.namespace_decl.body);
        return;
    }
    if (node->type == AST_ACCESS_MODIFIER) {
        irgen_validate_top_level(builder, node->data.access_modifier.member);
        return;
    }
    if (node->type == AST_FUNCTION_DECLARATION || node->type == AST_STATIC_FUNCTION_DECLARATION ||
        node->type == AST_CLASS_DECLARATION || node->type == AST_VARIABLE_DECLARATION ||
        node->type == AST_STATIC_VARIABLE_DECLARATION || node->type == AST_TEMPLATE_DECLARATION ||
        node->type == AST_USING_DIRECTIVE || node->type == AST_NAMESPACE_IMPORT ||
        node->type == AST_DELEGATE_DECLARATION || node->type == AST_ATTRIBUTE || node->type == AST_ATTRIBUTE_LIST ||
        node->type == AST_ASYNC_FUNCTION || node->type == AST_OPERATOR_OVERLOAD) {
        return;
    }
    KRT_COMPILE_ERROR(
        "Top-level executable statements are not supported; move statements into a function such as 'int main()'");
}
bool KrtIrGenerateFromAst(KrtIRBuilder* builder, ASTNode* ast, void* semantic_analyzer) {
    if (!builder || !ast) {
        return false;
    }
    builder->semantic_analyzer = semantic_analyzer;
    int first_layout = builder->layout_count;
    irgen_collect_classes(builder, ast);
    for (int i = first_layout; i < builder->layout_count; i++) {
        if (!irgen_resolve_base(builder, i, 0)) {
            return false;
        }
    }
    if (ast->type == AST_BLOCK || ast->type == AST_PROGRAM) {
        irgen_validate_top_level(builder, ast);
        irgen_declare_functions(builder, ast);
        if (ast->type == AST_PROGRAM) {
            builder->initializer_program = irgen_visit_statics(builder, ast, false) ? ast : NULL;
        }
        for (int i = 0; i < ast->data.block.statement_count; i++) {
            ASTNode* stmt = ast->data.block.statements ? ast->data.block.statements[i] : NULL;
            if (!stmt) {
                continue;
            }
            if (stmt->type == AST_BLOCK) {
                KrtIrGenerateFromAst(builder, stmt, semantic_analyzer);
            } else if (stmt->type == AST_NAMESPACE_DECLARATION) {
                krt_ir_generate_statement(builder, stmt);
            }
        }
        for (int i = 0; i < ast->data.block.statement_count; i++) {
            ASTNode* stmt = ast->data.block.statements[i];
            if (stmt->type == AST_BLOCK) {
                continue;
            }
            if (stmt->type == AST_FUNCTION_DECLARATION || stmt->type == AST_STATIC_FUNCTION_DECLARATION ||
                stmt->type == AST_CLASS_DECLARATION) {
                krt_ir_generate_statement(builder, stmt);
            }
        }
    } else {
        irgen_validate_top_level(builder, ast);
        krt_ir_generate_statement(builder, ast);
    }
    if (ast->type == AST_PROGRAM) {
        builder->initializer_program = NULL;
    }
    return true;
}
static KrtIRValue convert_to_string_if_needed(KrtIRBuilder* builder, ASTNode* expr_node, KrtIRValue value) {
    if (!expr_node || !builder) {
        return value;
    }
    if (irgen_is_string_expression(builder, expr_node)) {
        return value;
    }
    if (is_null_expression(expr_node)) {
        return KrtIrStringConst(builder, "");
    }
    KrtTokenType token = KrtSourceStorage(expr_node->resolved_type);
    if (token == TOKEN_EOF || token == TOKEN_UNKNOWN) {
        token = value.value_type;
    }
    if (token == TOKEN_BOOL || token == TOKEN_CHAR || KrtTokenIntegerBits(token)) {
        return KrtIrIntToString(builder, value);
    }
    if (irgen_is_float_token(token)) {
        return KrtIrDoubleToString(builder, value);
    }
    return value;
}
