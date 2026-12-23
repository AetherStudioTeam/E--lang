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

char* krt_ir_mangle_class_method_name(const char* class_name, const char* method_name, KrtTokenType* param_types,
                                      int param_count);
bool irgen_class_derives_from(const KrtIRBuilder* builder, int index, int root);
const ASTNode* irgen_find_method(const KrtIRClassLayout* layout, const char* owner, const char* method,
                                 const char* resolved, int arity);
int irgen_builtin_tag(KrtTokenType token);
bool irgen_is_scalar(KrtSourceType type);
KrtIRValue irgen_checked_cast(KrtIRBuilder* builder, KrtIRValue object, KrtSourceType target, bool test,
                              const char* binding);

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
static void krt_ir_generate_statement(KrtIRBuilder* builder, ASTNode* stmt);
static void krt_ir_generate_block(KrtIRBuilder* builder, ASTNode* block);
static KrtIRValue void_val_return(void);
static void krt_ir_generate_print(KrtIRBuilder* builder, ASTNode** values, int count, bool has_newline);
static KrtIRValue convert_to_string_if_needed(KrtIRBuilder* builder, ASTNode* expr_node, KrtIRValue value);
static int krt_ir_check_has_return(ASTNode* node);
static void krt_ir_ensure_main_entry(KrtIRBuilder* builder);
static void krt_ir_push_class_context(KrtIRBuilder* builder, const char* class_name);
static void krt_ir_pop_class_context(KrtIRBuilder* builder);
KrtIRValue KrtIrSyscall(KrtIRBuilder* builder, KrtIRValue syscall_num, KrtIRValue* args, int arg_count);
static const char* krt_ir_current_class_context(KrtIRBuilder* builder);
static char* krt_ir_mangle_static_member(const char* class_name, const char* member_name);
static char* krt_ir_mangle_generic_static_member(const char* class_name, const char* member_name,
                                                 const char** type_args, int type_arg_count);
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

static KrtTokenType irgen_result_storage_type(const KrtFunctionType* fn) {
    if (!fn) {
        return TOKEN_EOF;
    }
    return fn->result.is_array ? TOKEN_EOF : KrtSourceStorage(fn->result);
}

static KrtTokenType irgen_function_decl_return_type(const ASTNode* stmt) {
    if (!stmt) {
        return TOKEN_EOF;
    }
    if (stmt->function_type) {
        return irgen_result_storage_type(stmt->function_type);
    }
    return stmt->type == AST_STATIC_FUNCTION_DECLARATION ? stmt->data.static_function_decl.return_type
                                                         : stmt->data.function_decl.return_type;
}

static bool irgen_cast_materializes_array(KrtIRBuilder* builder, ASTNode* expr) {
    if (!KrtAstIsArrayView(expr) || expr->data.cast_expr.target_type != TOKEN_UINT8) {
        return false;
    }
    ASTNode* value = expr->data.cast_expr.expression;
    return value && (KrtIrExprIsString(builder, value) ||
                     (!KrtSourceIsPointer(value->resolved_type) &&
                      (value->resolved_type.token == TOKEN_STRING || value->resolved_type.token == TOKEN_TYPE_STRING)));
}

static KrtIRFunction* irgen_create_function(KrtIRBuilder* builder, const char* name, KrtIRParam* params,
                                            int param_count, KrtTokenType return_type) {
    KrtIRFunction* func = KrtIrFunctionCreate(builder, name, params, param_count, return_type);
    return func;
}

static KrtIRBasicBlock* irgen_create_block(KrtIRBuilder* builder, const char* label) {
    KrtIRBasicBlock* block = KrtIrBlockCreate(builder, label);
    return block;
}

static int irgen_size_from_token(KrtTokenType t) {
    if (KrtTokenIntegerBits(t)) {
        return KrtTokenIntegerSize(t);
    }
    switch (t) {
    case TOKEN_INT8:
    case TOKEN_UINT8:
    case TOKEN_CHAR:
    case TOKEN_BOOL:
        return 1;
    case TOKEN_INT16:
    case TOKEN_UINT16:
        return 2;
    case TOKEN_INT32:
    case TOKEN_UINT32:
    case TOKEN_FLOAT32:
        return 4;
    case TOKEN_VOID:
    case TOKEN_EOF:
    case TOKEN_UNKNOWN:
    case TOKEN_FN:
        /* Not data; callers must treat 0 as "no stride". */
        return 0;
    default:
        return 8;
    }
}

/* Element token for an array expression.  TOKEN_EOF means "not an array, or
 * the element type could not be resolved"; callers must treat that as
 * "unknown stride" and not as a byte count. */
static int irgen_array_element_size(KrtIRBuilder* builder, ASTNode* array_expr) {
    return irgen_size_from_token(KrtIrArrayElementType(builder, array_expr));
}

/* Only compiler-allocated arrays carry a length header before the data.  A
 * view over a caller-supplied buffer (`(T[])ptr`) does not, so reading that
 * header would fault. */
static int irgen_is_syscall_method(const char* class_name, const char* method_name) {
    return class_name && method_name && strcmp(class_name, "Sys") == 0 && strcmp(method_name, "syscall") == 0;
}

typedef struct {
    char** type_args;
    int type_arg_count;
} KrtGenericContext;

static _Thread_local KrtGenericContext g_generic_context = {NULL, 0};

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

typedef enum {
    IRGEN_FUNC_MALLOC = 0,
    IRGEN_FUNC_FREE,
    IRGEN_FUNC_STORE_PTR,
    IRGEN_FUNC_LOAD_PTR,
    IRGEN_FUNC_STRING_CONCAT,
    IRGEN_FUNC_INT32_TO_STRING,
    IRGEN_FUNC_IS_INSTANCE,
    IRGEN_FUNC_AS_INSTANCE,
    IRGEN_FUNC_LINQ_WHERE,
    IRGEN_FUNC_LINQ_ORDERBY,
    IRGEN_FUNC_LINQ_GROUPBY,
    IRGEN_FUNC_LINQ_SELECT,
    IRGEN_FUNC_STACK_ALLOC,
    IRGEN_FUNC_AWAIT_TASK,
    IRGEN_FUNC_NULL_COALESCE,
    IRGEN_FUNC_NULL_CONDITIONAL,
    IRGEN_FUNC_MONITOR_ENTER,
    IRGEN_FUNC_MONITOR_EXIT,
    IRGEN_FUNC_PIN_OBJECT,
    IRGEN_FUNC_UNPIN_OBJECT,
    IRGEN_FUNC_DISPOSE,
    IRGEN_FUNC_RETHROW_EXCEPTION,
    IRGEN_FUNC_THROW_EXCEPTION,
    IRGEN_FUNC_GET_VARIABLE_ADDRESS,
    IRGEN_FUNC_SIZE_OF_POINTER,
    IRGEN_FUNC_ARRAY_GET,
    IRGEN_FUNC_ARRAY_SIZE,
    IRGEN_FUNC_COUNT
} IrGenBuiltinFunction;

static const char* g_builtin_function_names[IRGEN_FUNC_COUNT] = {
    "KrtMalloc",           "KrtFree",           "KrtStorePtr",
    "KrtLoadPtr",          "KrtStringConcat",   "KrtInt32ToString",
    "KrtIsInstance",       "KrtAsInstance",     "KrtLinqWhere",
    "KrtLinqOrderBy",      "KrtLinqGroupBy",    "KrtLinqSelect",
    "KrtStackAlloc",       "KrtAwaitTask",      "KrtNullCoalesce",
    "KrtNullConditional",  "Monitor_Enter",     "Monitor_Exit",
    "KrtPinObject",        "KrtUnpinObject",    "Dispose",
    "KrtRethrowException", "KrtThrowException", "KrtGetVariableAddress",
    "KrtSizeOfPointer",    "array_get",         "array_size"};

/* Callers pass IrGenBuiltinFunction constants, which are always in range;
 * the bounds check only guards against a corrupted/out-of-range id. */
static const char* irgen_get_builtin_func(IrGenBuiltinFunction func_id) {
    if (func_id >= 0 && func_id < IRGEN_FUNC_COUNT) {
        return g_builtin_function_names[func_id];
    }
    return NULL;
}

static KrtIRValue irgen_call_builtin_1arg(KrtIRBuilder* builder, IrGenBuiltinFunction func_id, KrtIRValue arg0) {
    KrtIRValue args[1] = {arg0};
    return KrtIrCall(builder, irgen_get_builtin_func(func_id), args, 1);
}

static KrtIRValue irgen_call_builtin_2args(KrtIRBuilder* builder, IrGenBuiltinFunction func_id, KrtIRValue arg0,
                                           KrtIRValue arg1) {
    KrtIRValue args[2] = {arg0, arg1};
    return KrtIrCall(builder, irgen_get_builtin_func(func_id), args, 2);
}

static KrtIRValue irgen_call_builtin_3args(KrtIRBuilder* builder, IrGenBuiltinFunction func_id, KrtIRValue arg0,
                                           KrtIRValue arg1, KrtIRValue arg2) {
    KrtIRValue args[3] = {arg0, arg1, arg2};
    return KrtIrCall(builder, irgen_get_builtin_func(func_id), args, 3);
}

static KrtIRValue irgen_call_builtin_4args(KrtIRBuilder* builder, IrGenBuiltinFunction func_id, KrtIRValue arg0,
                                           KrtIRValue arg1, KrtIRValue arg2, KrtIRValue arg3) {
    KrtIRValue args[4] = {arg0, arg1, arg2, arg3};
    return KrtIrCall(builder, irgen_get_builtin_func(func_id), args, 4);
}

static KrtIRValue irgen_allocate_memory(KrtIRBuilder* builder, KrtIRValue size_val);
static void irgen_ensure_exception_runtime(KrtIRBuilder* builder);
static bool irgen_is_entry_name(const char* name) {
    return name && (!strcmp(name, "main") || !strcmp(name, "_start") || !strcmp(name, "_KrtMainEntry"));
}

static char* krt_ir_mangle_call_function_name(KrtIRBuilder* builder, const char** ns_path, const char* base_name,
                                              ASTNode** call_args, int arg_count);
static KrtIRValue irgen_expr_member_access(KrtIRBuilder* builder, ASTNode* expr);
static KrtIRValue irgen_mark_array_length(KrtIRBuilder* builder, KrtIRValue array, KrtIRValue length);

static KrtIRValue irgen_allocate_array(KrtIRBuilder* builder, ASTNode* length, KrtTokenType element_type) {
    int element_size = irgen_size_from_token(element_type);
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
        char valid_label[64], fail_label[64];
        int id = builder->label_counter++;
        snprintf(valid_label, sizeof(valid_label), "array_size_valid_%d", id);
        snprintf(fail_label, sizeof(fail_label), "array_size_fail_%d", id);
        KrtIRBasicBlock* valid = irgen_create_block(builder, valid_label);
        KrtIRBasicBlock* fail = irgen_create_block(builder, fail_label);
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

static KrtIRValue irgen_expr_new_array_expression(KrtIRBuilder* builder, ASTNode* expr) {
    return irgen_allocate_array(builder, expr->data.new_array_expr.size, expr->data.new_array_expr.type_token);
}

static KrtIRValue irgen_allocate_memory(KrtIRBuilder* builder, KrtIRValue size_val) {
    if (builder->seed_allocate) {
        return KrtIrCall(builder, builder->seed_allocate->name, &size_val, 1);
    }
    const int header_size = KRT_IRGEN_HEAP_HEADER_SIZE;
    char result_name[64];
    char success_label[64];
    char failure_label[64];
    char end_label[64];
    int label_id = builder->label_counter++;
    snprintf(result_name, sizeof(result_name), "__krt_malloc_result_%d", label_id);
    snprintf(success_label, sizeof(success_label), "malloc_success_%d", label_id);
    snprintf(failure_label, sizeof(failure_label), "malloc_failure_%d", label_id);
    snprintf(end_label, sizeof(end_label), "malloc_end_%d", label_id);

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

    KrtIRBasicBlock* success_block = irgen_create_block(builder, success_label);
    KrtIRBasicBlock* failure_block = irgen_create_block(builder, failure_label);
    KrtIRBasicBlock* end_block = irgen_create_block(builder, end_label);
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
    char valid_label[64], end_label[64];
    int id = builder->label_counter++;
    snprintf(valid_label, sizeof(valid_label), "array_length_store_%d", id);
    snprintf(end_label, sizeof(end_label), "array_length_end_%d", id);
    KrtIRBasicBlock* valid = irgen_create_block(builder, valid_label);
    KrtIRBasicBlock* end = irgen_create_block(builder, end_label);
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

    char free_label[64];
    char end_label[64];
    int label_id = builder->label_counter++;
    snprintf(free_label, sizeof(free_label), "free_release_%d", label_id);
    snprintf(end_label, sizeof(end_label), "free_end_%d", label_id);

    KrtIRBasicBlock* free_block = irgen_create_block(builder, free_label);
    KrtIRBasicBlock* end_block = irgen_create_block(builder, end_label);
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
    if (KrtTokenIntegerBits(type) || type == TOKEN_FLOAT32 || type == TOKEN_FLOAT64) {
        value = KrtIrCast(builder, value, type);
    }
    KrtIrStorePtrSized(builder, base, offset < 0 ? 0 : offset, value, KrtTokenIntegerBits(type) > 64 ? 16 : 8);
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

    KrtIRBasicBlock* valid = irgen_create_block(builder, "virt_receiver");
    KrtIRBasicBlock* fail = irgen_create_block(builder, "virt_null");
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
            end = irgen_create_block(builder, "virt_end");
        }
        KrtIRBasicBlock* call = irgen_create_block(builder, "virt_call");
        KrtIRBasicBlock* next = irgen_create_block(builder, "virt_next");
        KrtIRValue id = KrtIrInteger((KrtUInt128)i, TOKEN_INT64);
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
        return false;
    }
    KRT_IRGEN_FREE(args);
    KrtIRValue fallback = KrtIrCall(builder, resolved_mangled, iargs, ac + 1);
    if (result_type != TOKEN_VOID) {
        KrtIrStore(builder, slot, fallback);
    }
    KrtIrJump(builder, end);
    KrtIrBlockSetCurrent(builder, end);
    *out_result = result_type == TOKEN_VOID ? void_val_return() : KrtIrLoad(builder, slot);
    return true;
}

static KrtIRValue irgen_box_if_needed(KrtIRBuilder* builder, KrtTokenType target, ASTNode* source, KrtIRValue value) {
    if (target != TOKEN_OBJECT || !source || !irgen_is_scalar(source->resolved_type) ||
        KrtIrArrayExprElementType(builder, source) != TOKEN_EOF) {
        return value;
    }
    KrtTokenType token = source->resolved_type.token;
    int size = KrtTokenIntegerBits(token) > 64 ? 16 : KRT_IRGEN_POINTER_SIZE;
    KrtIRValue box = irgen_allocate_memory(builder, KrtIrImm(builder, size));
    KrtIRBasicBlock* guard_end = KrtIrAllocGuardStart(builder, box, "box");
    KrtIrStorePtrSized(builder, box, 0, value, size);
    KrtIrStorePtr(builder, box, -KRT_IRGEN_HEAP_HEADER_SIZE,
                  KrtIrInteger((KrtUInt128)irgen_builtin_tag(token), TOKEN_INT64));
    KrtIrAllocGuardEnd(builder, guard_end);
    return box;
}

static KrtIRValue irgen_value_for_type(KrtIRBuilder* builder, ASTNode* source, KrtTokenType target) {
    return irgen_box_if_needed(builder, target, source, krt_ir_generate_expression(builder, source));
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
static KrtIRValue irgen_linq_where(KrtIRBuilder* builder, KrtIRValue source, KrtIRValue predicate) {
    return irgen_call_builtin_2args(builder, IRGEN_FUNC_LINQ_WHERE, source, predicate);
}

static KrtIRValue irgen_linq_orderby(KrtIRBuilder* builder, KrtIRValue source, int ascending) {
    return irgen_call_builtin_3args(builder, IRGEN_FUNC_LINQ_ORDERBY, source, KrtIrImm(builder, ascending ? 1 : 0),
                                    KRT_IMM_ZERO(builder));
}

static KrtIRValue irgen_linq_groupby(KrtIRBuilder* builder, KrtIRValue source, KrtIRValue key_expr,
                                     KrtIRValue elem_expr, const char* into_var) {
    KrtIRValue into_str = into_var ? KrtIrStringConst(builder, into_var) : KrtIrStringConst(builder, "");
    return irgen_call_builtin_4args(builder, IRGEN_FUNC_LINQ_GROUPBY, source, key_expr, elem_expr, into_str);
}

static KrtIRValue irgen_linq_select(KrtIRBuilder* builder, KrtIRValue source, KrtIRValue selector) {
    return irgen_call_builtin_2args(builder, IRGEN_FUNC_LINQ_SELECT, source, selector);
}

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
    KrtIrVarTypePush(builder, slot_name, KrtSourceStorage(result), 0);
    KrtIRBasicBlock* present = irgen_create_block(builder, "nullable_present");
    KrtIRBasicBlock* missing = irgen_create_block(builder, "nullable_missing");
    KrtIRBasicBlock* end = irgen_create_block(builder, "nullable_end");
    KrtIrBranch(builder, KrtIrCompare(builder, KRT_IR_NE, value, KRT_IMM_ZERO(builder)), present, missing);

    KrtIrBlockSetCurrent(builder, present);
    if (guarded) {
        value = irgen_load_field(builder, value, receiver->resolved_type.type_name,
                                 left->data.null_conditional.member_name);
        if (fallback && (!irgen_is_scalar(result) || left->data.null_conditional.resolved_is_array)) {
            KrtIRBasicBlock* non_null = irgen_create_block(builder, "nullable_field");
            KrtIrBranch(builder, KrtIrCompare(builder, KRT_IR_NE, value, KRT_IMM_ZERO(builder)), non_null, missing);
            KrtIrBlockSetCurrent(builder, non_null);
        }
    }
    KrtIrStore(builder, slot_name, value);
    KrtIrJump(builder, end);

    KrtIrBlockSetCurrent(builder, missing);
    KrtIrStore(builder, slot_name,
               fallback ? irgen_value_for_type(builder, fallback, result.token) : KRT_IMM_ZERO(builder));
    KrtIrJump(builder, end);

    KrtIrBlockSetCurrent(builder, end);
    return KrtIrLoad(builder, slot_name);
}

static void irgen_monitor_enter(KrtIRBuilder* builder, KrtIRValue lock_obj) {
    irgen_call_builtin_1arg(builder, IRGEN_FUNC_MONITOR_ENTER, lock_obj);
}

static void irgen_monitor_exit(KrtIRBuilder* builder, KrtIRValue lock_obj) {
    irgen_call_builtin_1arg(builder, IRGEN_FUNC_MONITOR_EXIT, lock_obj);
}

static void irgen_pin_object(KrtIRBuilder* builder, KrtIRValue obj) {
    /* The runtime has no moving collector, so pinning is a no-op; keep the
     * hook so `fixed` reads the same as in C#. */
    (void)builder;
    (void)obj;
}

static void irgen_unpin_object(KrtIRBuilder* builder, KrtIRValue obj) {
    (void)builder;
    (void)obj;
}

static void irgen_dispose(KrtIRBuilder* builder, KrtIRValue resource) {
    irgen_call_builtin_1arg(builder, IRGEN_FUNC_DISPOSE, resource);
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
        return irgen_is_float_token(KrtIrArrayElementType(builder, node->data.array_access.array));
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
    case AST_NULL:
        /* Semantic member binding preserves its declared carrier. In
         * particular, named references must not fall back to int32; named
         * scalar/enum carriers retain their own storage token as well. */
        return arg->resolved_type.token ? KrtSourceStorage(arg->resolved_type) : TOKEN_INT32;
    case AST_UNARY_OPERATION:
        return krt_ir_infer_mangle_type(builder, arg->data.unary_op.operand);
    case AST_ARRAY_ACCESS:
        return KrtIrArrayElementType(builder, arg->data.array_access.array);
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
    if (g_generic_context.type_arg_count > 0 && g_generic_context.type_args) {
        return krt_ir_mangle_generic_static_member(class_name, member_name, (const char**)g_generic_context.type_args,
                                                   g_generic_context.type_arg_count);
    }
    return name_mangle_simple(class_name, member_name);
}

static char* krt_ir_mangle_generic_static_member(const char* class_name, const char* member_name,
                                                 const char** type_args, int type_arg_count) {
    if (!class_name || !member_name) {
        return NULL;
    }

    size_t total_len = strlen(class_name) + strlen(member_name) + 16;
    for (int i = 0; i < type_arg_count; i++) {
        if (type_args[i]) {
            total_len += strlen(type_args[i]) + 1;
        }
    }

    char* result = (char*)KRT_MALLOC(total_len);
    if (!result) {
        return NULL;
    }

    strcpy(result, class_name);
    strcat(result, "__");

    for (int i = 0; i < type_arg_count; i++) {
        if (type_args[i]) {
            if (i > 0) {
                strcat(result, "_");
            }
            strcat(result, type_args[i]);
        }
    }

    strcat(result, "__");
    strcat(result, member_name);

    return result;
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
    if (!builder || !out_count) {
        if (out_count) {
            *out_count = 0;
        }
        return NULL;
    }

    if (builder->namespace_stack_size <= 0) {
        *out_count = 0;
        return NULL;
    }

    const char** path = (const char**)KRT_MALLOC(sizeof(const char*) * (size_t)(builder->namespace_stack_size + 1));
    if (!path) {
        *out_count = 0;
        return NULL;
    }

    for (int i = 0; i < builder->namespace_stack_size; i++) {
        path[i] = builder->namespace_stack[i];
    }
    path[builder->namespace_stack_size] = NULL;
    *out_count = builder->namespace_stack_size;

    return path;
}

static bool is_string_token(KrtTokenType token) {
    return token == TOKEN_TYPE_STRING || token == TOKEN_STRING;
}

static bool is_null_expression(ASTNode* expr) {
    return expr && (expr->type == AST_NULL || expr->resolved_type.token == TOKEN_NULL);
}

static KrtIRValue irgen_synth_strlen(KrtIRBuilder* builder, KrtIRValue s) {
    char nname[64], llabel[64], blabel[64], elabel[64], nlabel[64];
    int id = builder->label_counter++;
    snprintf(nname, sizeof(nname), "__slen_%d", id);
    snprintf(llabel, sizeof(llabel), "strlen_check_%d", id);
    snprintf(blabel, sizeof(blabel), "strlen_body_%d", id);
    snprintf(elabel, sizeof(elabel), "strlen_end_%d", id);
    snprintf(nlabel, sizeof(nlabel), "strlen_nonnull_%d", id);
    s = KrtIrCast(builder, s, TOKEN_UINT64);

    KrtIrAlloc(builder, nname);
    KrtIrStore(builder, nname, KRT_IMM_ZERO(builder));

    KrtIRBasicBlock* check = irgen_create_block(builder, llabel);
    KrtIRBasicBlock* body = irgen_create_block(builder, blabel);
    KrtIRBasicBlock* end = irgen_create_block(builder, elabel);
    KrtIRBasicBlock* nonnull = irgen_create_block(builder, nlabel);
    KrtIrBranch(builder, KrtIrCompare(builder, KRT_IR_NE, s, KRT_IMM_ZERO(builder)), nonnull, end);
    KrtIrBlockSetCurrent(builder, nonnull);
    KrtIrJump(builder, check);

    KrtIrBlockSetCurrent(builder, check);
    KrtIRValue i = KrtIrLoad(builder, nname);
    KrtIRValue addr = KrtIrAdd(builder, s, i);
    KrtIRValue c = KrtIrLoadPtrSized(builder, addr, 0, 1);
    KrtIrBranch(builder, KrtIrCompare(builder, KRT_IR_NE, c, KRT_IMM_ZERO(builder)), body, end);

    KrtIrBlockSetCurrent(builder, body);
    KrtIrStore(builder, nname, KrtIrAdd(builder, i, KrtIrImm(builder, 1)));
    KrtIrJump(builder, check);

    KrtIrBlockSetCurrent(builder, end);
    return KrtIrLoad(builder, nname);
}

static KrtIRValue irgen_synth_strcat(KrtIRBuilder* builder, KrtIRValue a, KrtIRValue b) {
    a = KrtIrCast(builder, a, TOKEN_UINT64);
    b = KrtIrCast(builder, b, TOKEN_UINT64);
    KrtIRValue la = irgen_synth_strlen(builder, a);
    KrtIRValue lb = irgen_synth_strlen(builder, b);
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
    KrtIRBasicBlock* neq = irgen_create_block(builder, "seq_diff_x");
    KrtIRBasicBlock* end = irgen_create_block(builder, eb);
    KrtIRBasicBlock* left_check = irgen_create_block(builder, "seq_left_check");
    KrtIRBasicBlock* right_check = irgen_create_block(builder, "seq_right_check");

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

static void krt_ir_ensure_main_entry(KrtIRBuilder* builder) {
    if (!builder || !builder->module) {
        return;
    }
    KrtIRFunction* main_func = builder->module->functions;
    while (main_func) {
        if (main_func->name && strcmp(main_func->name, "main") == 0) {
            builder->module->main_function = main_func;
            return;
        }
        main_func = main_func->next;
    }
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
                    KrtTokenType type = KrtSourceStorage(expr->resolved_type);
                    return KrtIrTyped(builder, KrtIrLoadPtrSized(builder, argument, 0, irgen_size_from_token(type)),
                                      type);
                }
                return argument;
            }
        }
    }

    const char* current_class = krt_ir_current_class_context(builder);
    if (current_class && expr->is_implicit_field) {
        return irgen_load_field(builder, KrtIrArg(builder, 0), current_class, var_name);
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
        if (member->type == AST_CONSTRUCTOR_DECLARATION && member->data.constructor_decl.parameter_count == arg_count) {
            return member;
        }
    }
    return NULL;
}

static KrtIRValue irgen_expr_new_expression(KrtIRBuilder* builder, ASTNode* expr) {
    const char* class_name = expr->data.new_expr.class_name;
    int layout_size = KrtIrLayoutGetSize(builder, class_name);
    double alloc_size = (double)layout_size;

    KrtIRValue obj = irgen_allocate_memory(builder, KrtIrImm(builder, alloc_size));
    KrtIRBasicBlock* guard_end = KrtIrAllocGuardStart(builder, obj, "new");
    int class_id = KrtIrLayoutFindIndex(builder, class_name);
    if (class_id >= 0) {
        KrtIrStorePtrSized(builder, obj, -KRT_IRGEN_HEAP_HEADER_SIZE, KrtIrInteger((KrtUInt128)class_id, TOKEN_INT64),
                           8);
    }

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
                    if (ctor_decl->type == AST_FUNCTION_DECLARATION) {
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
                    } else {
                        decl_params[i + 1].name = ctor_decl->data.constructor_decl.parameters[i];
                        decl_params[i + 1].type = ctor_decl->function_type
                                                      ? KrtSourceAbiStorage(ctor_decl->function_type->parameters[i])
                                                      : ctor_decl->data.constructor_decl.parameter_types[i];
                        decl_params[i + 1].is_array =
                            ctor_decl->function_type && ctor_decl->function_type->parameters[i].is_array_parameter;
                    }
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

    char lbl_rhs[64], lbl_false[64], lbl_end[64];
    snprintf(lbl_rhs, sizeof(lbl_rhs), "%s_rhs_%d", is_or ? "or" : "and", id);
    snprintf(lbl_false, sizeof(lbl_false), "%s_short_%d", is_or ? "or" : "and", id);
    snprintf(lbl_end, sizeof(lbl_end), "%s_end_%d", is_or ? "or" : "and", id);

    KrtIRBasicBlock* rhs_block = irgen_create_block(builder, lbl_rhs);
    KrtIRBasicBlock* short_block = irgen_create_block(builder, lbl_false);
    KrtIRBasicBlock* end_block = irgen_create_block(builder, lbl_end);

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
    bool is_array = argument->type == AST_ARRAY_LITERAL || KrtIrArrayExprElementType(builder, argument) != TOKEN_EOF;
    KrtTokenType type = KrtSourceAbiStorage(parameter);
    if (parameter.is_ref || KrtSourceIsPointer(parameter) ||
        (!is_array && (KrtTokenIntegerBits(type) || irgen_is_float_token(type)))) {
        return KrtIrCast(builder, value, type);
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
        rhs = irgen_box_if_needed(builder, KrtSourceStorage(expr->data.binary_op.left->resolved_type),
                                  expr->data.binary_op.right, rhs);
        if (expr->data.binary_op.left->type == AST_IDENTIFIER) {
            const char* name = expr->data.binary_op.left->data.identifier_name;
            if (expr->data.binary_op.left->is_ref_binding) {
                KrtTokenType type = KrtSourceStorage(expr->data.binary_op.left->resolved_type);
                KrtIrStorePtrSized(builder, irgen_address(builder, expr->data.binary_op.left), 0,
                                   KrtIrCast(builder, rhs, type), irgen_size_from_token(type));
                return rhs;
            }
            if (expr->data.binary_op.left->is_implicit_field) {
                irgen_store_field(builder, KrtIrArg(builder, 0), krt_ir_current_class_context(builder), name, rhs);
            } else {
                KrtIrStore(builder, KrtIrVarTypeResolveIRName(builder, name), rhs);
            }
            return rhs;
        }
        if (expr->data.binary_op.left->type == AST_MEMBER_ACCESS) {
            ASTNode* objexpr = expr->data.binary_op.left->data.member_access.object;
            const char* member_name = expr->data.binary_op.left->data.member_access.member_name;
            if (objexpr->type == AST_THIS) {
                const char* current_class = krt_ir_current_class_context(builder);

                KrtIRValue this_val = KrtIrArg(builder, 0);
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
        bool left_is_string = KrtIrExprIsString(builder, expr->data.binary_op.left);
        bool right_is_string = KrtIrExprIsString(builder, expr->data.binary_op.right);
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
        if (KrtIrExprIsString(builder, expr->data.binary_op.left) ||
            KrtIrExprIsString(builder, expr->data.binary_op.right)) {
            KRT_COMPILE_ERROR("String values do not support relational comparisons");
        }
        if (floating) {
            return KrtIrCompare(builder, KRT_IR_FLT, lhs, rhs);
        }
        return KrtIrCompare(builder, KRT_IR_LT, lhs, rhs);
    case TOKEN_GREATER:
        if (KrtIrExprIsString(builder, expr->data.binary_op.left) ||
            KrtIrExprIsString(builder, expr->data.binary_op.right)) {
            KRT_COMPILE_ERROR("String values do not support relational comparisons");
        }
        if (floating) {
            return KrtIrCompare(builder, KRT_IR_FGT, lhs, rhs);
        }
        return KrtIrCompare(builder, KRT_IR_GT, lhs, rhs);
    case TOKEN_EQUAL: {
        bool left_string = KrtIrExprIsString(builder, expr->data.binary_op.left);
        bool right_string = KrtIrExprIsString(builder, expr->data.binary_op.right);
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
        if (KrtIrExprIsString(builder, expr->data.binary_op.left) ||
            KrtIrExprIsString(builder, expr->data.binary_op.right)) {
            KRT_COMPILE_ERROR("String values do not support relational comparisons");
        }
        if (floating) {
            return KrtIrCompare(builder, KRT_IR_FLE, lhs, rhs);
        }
        return KrtIrCompare(builder, KRT_IR_LE, lhs, rhs);
    case TOKEN_GREATER_EQUAL:
        if (KrtIrExprIsString(builder, expr->data.binary_op.left) ||
            KrtIrExprIsString(builder, expr->data.binary_op.right)) {
            KRT_COMPILE_ERROR("String values do not support relational comparisons");
        }
        if (floating) {
            return KrtIrCompare(builder, KRT_IR_FGE, lhs, rhs);
        }
        return KrtIrCompare(builder, KRT_IR_GE, lhs, rhs);
    case TOKEN_NOT_EQUAL: {
        bool left_string = KrtIrExprIsString(builder, expr->data.binary_op.left);
        bool right_string = KrtIrExprIsString(builder, expr->data.binary_op.right);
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
        operand = KrtIrTyped(builder, KrtIrLoadPtrSized(builder, address, 0, irgen_size_from_token(type)), type);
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
            KrtIrStorePtrSized(builder, address, 0, next, irgen_size_from_token(operand.value_type));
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
static KrtIRValue irgen_expr_member_access(KrtIRBuilder* builder, ASTNode* expr) {
    if (expr->data.member_access.resolved_builtin_member == KRT_BUILTIN_MEMBER_STRING_LENGTH) {
        KrtIRValue string = krt_ir_generate_expression(builder, expr->data.member_access.object);
        return KrtIrTyped(builder, irgen_synth_strlen(builder, string), TOKEN_INT32);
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

    if (expr->data.member_access.object && expr->data.member_access.object->type == AST_THIS) {
        const char* current_class = krt_ir_current_class_context(builder);
        const char* field_name = expr->data.member_access.member_name;

        KrtIRValue this_val = KrtIrArg(builder, 0);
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
        for (int i = 0; i < count; i++) {
            args[i] = irgen_typed_call_argument(builder, expr, i);
        }
        args[count] = closure;
        return KrtIrCallIndirect(builder, code, args, count + 1, expr->function_type);
    }
    const char* func_name = expr->data.call.name;

    if (!expr->data.call.object && strcmp(func_name, irgen_get_builtin_func(IRGEN_FUNC_MALLOC)) == 0 &&
        expr->data.call.argument_count == 1) {
        KrtIRValue size = krt_ir_generate_expression(builder, expr->data.call.arguments[0]);
        return irgen_allocate_memory(builder, size);
    }

    if (!expr->data.call.object && strcmp(func_name, irgen_get_builtin_func(IRGEN_FUNC_FREE)) == 0 &&
        expr->data.call.argument_count == 1) {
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
                                          : KrtIrArg(builder, 0);
                int ac = expr->data.call.argument_count;
                KrtIRValue* iargs = KRT_IRGEN_ALLOC_ARGS(ac + 1);
                KRT_IRGEN_CHECK_ALLOC(iargs, void_val_return());
                KRT_IRGEN_SET_ARG(iargs, 0, this_val);
                for (int i = 0; i < ac; i++) {
                    KRT_IRGEN_SET_ARG(iargs, i + 1, irgen_typed_call_argument(builder, expr, i));
                }
                KrtIRValue dispatched = {0};
                const char* owner_class =
                    expr->data.call.resolved_class_name ? expr->data.call.resolved_class_name : class_name;
                if (irgen_emit_virtual_dispatch(builder, owner_class, func_name, call_func_name, iargs, ac,
                                                &dispatched)) {
                    if (expr->function_type) {
                        dispatched = KrtIrTyped(builder, dispatched, irgen_result_storage_type(expr->function_type));
                    }
                    KRT_IRGEN_SAFE_FREE(iargs);
                    KRT_IRGEN_SAFE_FREE(fallback_mangled);
                    return dispatched;
                }
                KrtIRValue iresult = KrtIrCall(builder, call_func_name, iargs, ac + 1);
                if (expr->function_type) {
                    iresult = KrtIrTyped(builder, iresult, irgen_result_storage_type(expr->function_type));
                }
                KRT_IRGEN_SAFE_FREE(iargs);
                KRT_IRGEN_SAFE_FREE(fallback_mangled);
                return iresult;
            }

            KrtIRValue* args = NULL;
            if (expr->data.call.argument_count > 0) {
                args = KRT_IRGEN_ALLOC_ARGS(expr->data.call.argument_count);
                KRT_IRGEN_CHECK_ALLOC(args, void_val_return());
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

    if (strcmp(func_name, "delete") == 0 && expr->data.call.object && expr->data.call.object->type == AST_IDENTIFIER) {
        const char* class_name = expr->data.call.object->data.identifier_name;
        char* dtor_name = krt_ir_mangle_static_member(class_name, "destructor");
        if (dtor_name) {
            if (expr->data.call.argument_count > 0) {
                KrtIRValue obj = krt_ir_generate_expression(builder, expr->data.call.arguments[0]);
                irgen_free_memory(builder, obj);
            }
            KRT_IRGEN_FREE(dtor_name);
        }
        return void_val_return();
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
            if (param_types) {
                krt_ir_fill_param_types_for_mangle(builder, expr->data.call.arguments, arg_count, param_types);
                if (expr->function_type && expr->function_type->parameter_count == arg_count) {
                    for (int i = 0; i < arg_count; i++) {
                        param_types[i] = KrtSourceStorage(expr->function_type->parameters[i]);
                    }
                }
            }
        }

        call_mangled = name_mangle_function(NULL, func_name, param_types, arg_count);
        if (param_types) {
            KRT_FREE(param_types);
        }
        call_func_name = call_mangled ? call_mangled : func_name;
    }

    KrtIRValue* args = NULL;
    if (expr->data.call.argument_count > 0) {
        args = KRT_IRGEN_ALLOC_ARGS(expr->data.call.argument_count);
        KRT_IRGEN_CHECK_ALLOC(args, void_val_return());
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
            result = KrtIrTyped(builder, result, irgen_result_storage_type(expr->function_type));
        }
    }
    KRT_IRGEN_SAFE_FREE(args);
    KRT_IRGEN_SAFE_FREE(call_mangled);
    return result;
}
static KrtIRValue irgen_expr_static_method_call(KrtIRBuilder* builder, ASTNode* expr) {
    const char* class_name = expr->data.static_call.class_name;
    const char* method_name = expr->data.static_call.method_name;

    char* mangled = NULL;
    const char* call_func_name = expr->data.static_call.resolved_mangled_name;
    if (!call_func_name) {
        const char* ns_path[2] = {class_name, NULL};
        mangled = krt_ir_mangle_call_function_name(builder, ns_path, method_name, expr->data.static_call.arguments,
                                                   expr->data.static_call.argument_count);
        call_func_name = mangled ? mangled : method_name;
    }

    KrtIRValue* args = NULL;
    if (expr->data.static_call.argument_count > 0) {
        args = KRT_IRGEN_ALLOC_ARGS(expr->data.static_call.argument_count);
        KRT_IRGEN_CHECK_ALLOC(args, void_val_return());
        for (int i = 0; i < expr->data.static_call.argument_count; i++) {
            KRT_IRGEN_SET_ARG(args, i, irgen_call_argument(builder, expr->data.static_call.arguments[i]));
        }
    }

    KrtIRValue result = {0};
    if (irgen_is_syscall_method(class_name, method_name) && expr->data.static_call.argument_count > 0) {
        result = KrtIrSyscall(builder, args[0], args + 1, expr->data.static_call.argument_count - 1);
    } else {
        result = KrtIrCall(builder, call_func_name, args, expr->data.static_call.argument_count);
    }
    KRT_IRGEN_SAFE_FREE(args);
    KRT_IRGEN_SAFE_FREE(mangled);
    return result;
}
static KrtIRValue irgen_expr_ternary_operation(KrtIRBuilder* builder, ASTNode* expr) {
    KrtIRValue cond = krt_ir_generate_expression(builder, expr->data.ternary_op.condition);

    char true_label[32], false_label[32], end_label[32];
    snprintf(true_label, sizeof(true_label), "ternary_true_%d", builder->label_counter++);
    snprintf(false_label, sizeof(false_label), "ternary_false_%d", builder->label_counter++);
    snprintf(end_label, sizeof(end_label), "ternary_end_%d", builder->label_counter++);

    KrtIRBasicBlock* true_block = irgen_create_block(builder, true_label);
    KrtIRBasicBlock* false_block = irgen_create_block(builder, false_label);
    KrtIRBasicBlock* end_block = irgen_create_block(builder, end_label);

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
    int element_size = irgen_size_from_token(element_type);
    if (element_size <= 0) {
        element_size = 8;
    }

    KrtIRValue total_size = KrtIrMul(builder, KrtIrImm(builder, element_count), KrtIrImm(builder, element_size));
    KrtIRValue array_ptr = irgen_allocate_memory(builder, total_size);
    KrtIRBasicBlock* guard_end = KrtIrAllocGuardStart(builder, array_ptr, "array_literal");

    for (int i = 0; i < element_count; i++) {
        KrtIRValue elem_val = irgen_value_for_type(builder, expr->data.array_literal.elements[i], element_type);
        if (KrtTokenIntegerBits(element_type) || irgen_is_float_token(element_type)) {
            elem_val = KrtIrCast(builder, elem_val, element_type);
        }
        KrtIrArrayStoreSized(builder, array_ptr, KrtIrImm(builder, i), elem_val, element_size);
    }
    KrtIrAllocGuardEnd(builder, guard_end);
    return irgen_mark_array_length(builder, array_ptr, KrtIrImm(builder, element_count));
}

static KrtIRValue irgen_expr_array_literal(KrtIRBuilder* builder, ASTNode* expr) {
    return irgen_typed_array_literal(builder, expr, KrtIrArrayElementType(builder, expr));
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
    KrtTokenType element_type = KrtIrArrayElementType(builder, expr->data.array_access.array);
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
    KrtTokenType result = irgen_result_storage_type(expr->resolved_type.function);
    KrtIRFunction* function = irgen_create_function(builder, name, params, count + 1, result);
    KRT_FREE(params);

    KrtIRFunction* saved_func = builder->current_function;
    KrtIRBasicBlock* saved_block = builder->current_block;
    ASTNode* saved_lambda = builder->current_lambda;
    int saved_vars = builder->var_type_count;
    builder->current_lambda = expr;
    KrtIrFunctionSetEntry(builder, function);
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

static KrtIRValue irgen_expr_linq_query(KrtIRBuilder* builder, ASTNode* expr) {
    ASTNode* from_clause = expr->data.linq_query.from_clause;
    if (!from_clause || from_clause->type != AST_LINQ_FROM) {
        return void_val_return();
    }

    KrtIRValue source = krt_ir_generate_expression(builder, from_clause->data.linq_from.source);

    for (int i = 0; i < expr->data.linq_query.clause_count; i++) {
        ASTNode* clause = expr->data.linq_query.clauses[i];
        if (!clause) {
            continue;
        }

        switch (clause->type) {
        case AST_LINQ_WHERE:
            source = irgen_linq_where(builder, source, KRT_IMM_ZERO(builder));
            break;
        case AST_LINQ_ORDERBY:
            source = irgen_linq_orderby(builder, source, clause->data.linq_orderby.ascending ? 1 : 0);
            break;
        case AST_LINQ_LET: {
            KrtIRValue val = krt_ir_generate_expression(builder, clause->data.linq_let.expression);
            char var[64];
            snprintf(var, sizeof(var), "__let_%s", clause->data.linq_let.var_name);
            KrtIrAlloc(builder, var);
            KrtIrStore(builder, var, val);
            break;
        }
        case AST_LINQ_GROUP:
            source = irgen_linq_groupby(builder, source,
                                        krt_ir_generate_expression(builder, clause->data.linq_group.key_expression),
                                        krt_ir_generate_expression(builder, clause->data.linq_group.element_expression),
                                        clause->data.linq_group.into_var_name);
            break;
        default:
            break;
        }
    }

    if (expr->data.linq_query.select_clause && expr->data.linq_query.select_clause->type == AST_LINQ_SELECT) {
        KrtIRValue sel =
            expr->data.linq_query.select_clause->data.linq_select.expression
                ? krt_ir_generate_expression(builder, expr->data.linq_query.select_clause->data.linq_select.expression)
                : KRT_IMM_ZERO(builder);
        source = irgen_linq_select(builder, source, sel);
    }
    return source;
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
        }
        if (part_idx < part_count && expr->data.interpolated_string.string_parts[part_idx]) {
            result = irgen_synth_strcat(
                builder, result, KrtIrStringConst(builder, expr->data.interpolated_string.string_parts[part_idx]));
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
    KrtIRValue length = irgen_synth_strlen(builder, string);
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
        return irgen_checked_cast(builder, val, expr->declared_type, false, NULL);
    }
    if (expr->data.cast_expr.target_is_pointer) {
        if (irgen_cast_materializes_array(builder, expr)) {
            return irgen_materialize_string_array(builder, val);
        }
        return KrtIrCast(builder, val, expr->declared_type.pointer_depth ? TOKEN_UINT64 : TOKEN_EOF);
    }
    if (expr->data.cast_expr.target_type == TOKEN_OBJECT) {
        return irgen_box_if_needed(builder, TOKEN_OBJECT, expr->data.cast_expr.expression, val);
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
        if (object && object->type == AST_THIS) {
            class_name = class_name ? class_name : krt_ir_current_class_context(builder);
            return irgen_field_address(builder, KrtIrArg(builder, 0), class_name, member_name);
        }
        if (class_name) {
            return irgen_field_address(builder, krt_ir_generate_expression(builder, object), class_name, member_name);
        }
    }
    const char* name = operand->data.identifier_name;
    if (operand->is_implicit_field) {
        return irgen_field_address(builder, KrtIrArg(builder, 0), krt_ir_current_class_context(builder), name);
    }
    if (operand->is_function_reference && operand->resolved_type.function) {
        KrtFunctionType* signature = operand->resolved_type.function;
        KrtTokenType* types = KrtIrArenaAlloc(builder->arena, (signature->parameter_count + 1) * sizeof(*types));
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
                           irgen_size_from_token(KrtSourceStorage(expr->declared_type)));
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
        return KrtIrArg(builder, 0);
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
    case AST_STATIC_METHOD_CALL:
        return irgen_expr_static_method_call(builder, expr);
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
    case AST_LINQ_QUERY:
        return irgen_expr_linq_query(builder, expr);
        break;
    case AST_UNSAFE_CALL:
        return irgen_expr_unsafe_call(builder, expr);
        break;
    case AST_DEFAULT_EXPRESSION:
        return KRT_IMM_ZERO(builder);

    case AST_IS_EXPRESSION:
        return irgen_checked_cast(builder, krt_ir_generate_expression(builder, expr->data.is_expr.expression),
                                  expr->declared_type, true, expr->data.is_expr.binding_name);

    case AST_AS_EXPRESSION:
        return irgen_checked_cast(builder, krt_ir_generate_expression(builder, expr->data.as_expr.expression),
                                  expr->declared_type, false, NULL);

    case AST_SIZEOF_EXPRESSION:
        return KrtIrImm(builder, irgen_size_from_token(expr->data.sizeof_expr.type_token));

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
        KrtTokenType type = KrtSourceStorage(expr->resolved_type);
        int size = irgen_size_from_token(type);
        KrtTokenType op = expr->data.pointer_assignment.operator;
        if (!KrtSourceIsPointer(expr->resolved_type) && is_string_token(type) && op != TOKEN_ASSIGN) {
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
        KrtIRValue value = irgen_value_for_type(builder, expr->data.pointer_assignment.value, type);
        if (op != TOKEN_ASSIGN) {
            if (KrtSourceIsPointer(expr->resolved_type)) {
                value = KrtIrMul(builder, KrtIrCast(builder, value, TOKEN_UINT64),
                                 KrtIrInteger(irgen_array_element_size(builder, expr), TOKEN_UINT64));
            }
            value = irgen_compound_value(builder, op, type, old, value);
        }
        value = KrtIrCast(builder, value, type);
        KrtIrStorePtrSized(builder, pointer, 0, value, size);
        return value;
    }
    case AST_POINTER_DEREFERENCE: {
        KrtTokenType type = KrtSourceStorage(expr->resolved_type);
        return KrtIrTyped(builder,
                          KrtIrLoadPtrSized(builder,
                                            krt_ir_generate_expression(builder, expr->data.pointer_deref.pointer), 0,
                                            irgen_size_from_token(type)),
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
    KrtIRValue value =
        irgen_value_for_type(builder, stmt->data.assignment.value, KrtSourceStorage(stmt->resolved_type));
    const char* target_name = stmt->data.assignment.name;
    const char* current_class = krt_ir_current_class_context(builder);
    if (stmt->is_implicit_field) {
        irgen_store_field(builder, KrtIrArg(builder, 0), current_class, target_name, value);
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
    KrtIRValue current_val = stmt->is_implicit_field ? irgen_load_field(builder, KrtIrArg(builder, 0), owner, name)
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
                           KrtIrInteger(irgen_size_from_token(KrtSourceStorage(element)), TOKEN_UINT64));
        }
        result = irgen_compound_value(builder, stmt->data.compound_assignment.operator,
                                      KrtSourceStorage(stmt->resolved_type), current_val, rhs);
    }
    if (stmt->is_implicit_field) {
        irgen_store_field(builder, KrtIrArg(builder, 0), owner, name, result);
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
    KrtTokenType element_type = KrtIrArrayElementType(builder, array_expr);
    KrtIRValue value = irgen_value_for_type(builder, stmt->data.array_assignment.value, element_type);
    if (KrtTokenIntegerBits(element_type) || irgen_is_float_token(element_type)) {
        value = KrtIrCast(builder, value, element_type);
    } else if (element_type != TOKEN_BOOL && element_type != TOKEN_CHAR) {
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
    krt_ir_generate_statement(builder, stmt->data.for_stmt.body);
    KrtIrJump(builder, blocks[2]);

    KrtIrBlockSetCurrent(builder, blocks[2]);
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
    KrtIrJump(builder, blocks[0]);

    KrtIrBlockSetCurrent(builder, blocks[3]);
    KrtIrPopLoopContext(builder);
    return;
}
static void irgen_stmt_foreach_statement(KrtIRBuilder* builder, ASTNode* stmt) {
    char* var_name = stmt->data.foreach_stmt.var_name;
    ASTNode* iterable_expr = stmt->data.foreach_stmt.iterable;
    bool iterable_is_string = KrtIrExprIsString(builder, iterable_expr);
    KrtTokenType element_type = iterable_is_string ? TOKEN_CHAR : KrtIrArrayElementType(builder, iterable_expr);
    if (element_type == TOKEN_EOF) {
        element_type = TOKEN_UINT64;
    }
    int element_size = irgen_size_from_token(element_type);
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
        array_len = KrtIrCast(builder, irgen_synth_strlen(builder, iterable_value), TOKEN_INT64);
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
            return;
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
    const char* class_name = stmt->data.delete_stmt.resolved_class_name;
    if (!class_name && !KrtIrArrayExprIsManaged(builder, value)) {
        /* A view over caller-supplied storage or a string view has no heap
         * allocation header; delete is a no-op rather than an invalid munmap. */
        return;
    }
    if (class_name) {
        char* dtor_name = krt_ir_mangle_static_member(class_name, "destructor");
        if (dtor_name) {
            bool exists = false;
            KrtIRFunction* f = builder->module->functions;
            while (f) {
                if (strcmp(f->name, dtor_name) == 0) {
                    exists = true;
                    break;
                }
                f = f->next;
            }
            if (exists && value) {
                KrtIRValue* dtor_args = KRT_IRGEN_ALLOC_ARGS(1);
                if (dtor_args) {
                    KRT_IRGEN_SET_ARG(dtor_args, 0, obj);
                    KrtIrCall(builder, dtor_name, dtor_args, 1);
                    KRT_IRGEN_FREE(dtor_args);
                }
            }

            KRT_IRGEN_FREE(dtor_name);
        }
    }
    irgen_free_memory(builder, obj);
}
static void irgen_stmt_lock_statement(KrtIRBuilder* builder, ASTNode* stmt) {
    KrtIRValue lock_obj = krt_ir_generate_expression(builder, stmt->data.lock_stmt.lock_object);
    irgen_monitor_enter(builder, lock_obj);
    krt_ir_generate_statement(builder, stmt->data.lock_stmt.body);
    irgen_monitor_exit(builder, lock_obj);
    return;
}
static void irgen_stmt_fixed_statement(KrtIRBuilder* builder, ASTNode* stmt) {
    KrtIRValue fixed_expr = krt_ir_generate_expression(builder, stmt->data.fixed_statement.expression);
    const char* var_name = stmt->data.fixed_statement.variable_name;
    if (var_name) {
        KrtIrAlloc(builder, var_name);
        KrtIrStore(builder, var_name, fixed_expr);
    }

    irgen_pin_object(builder, fixed_expr);
    krt_ir_generate_statement(builder, stmt->data.fixed_statement.body);
    irgen_unpin_object(builder, fixed_expr);
    return;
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
    KrtIrFunctionSetEntry(builder, func);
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
static void irgen_guard_run_cleanup(KrtIRBuilder* builder, ASTNode* cleanup, const KrtIRValue* resource) {
    if (resource) {
        irgen_dispose(builder, *resource);
    } else if (cleanup) {
        krt_ir_generate_block(builder, cleanup);
    }
}

static void irgen_guard_cleanup(KrtIRBuilder* builder, ASTNode* cleanup, const KrtIRValue* resource) {
    KrtIrCall(builder, "__krt_try_leave", NULL, 0);
    irgen_guard_run_cleanup(builder, cleanup, resource);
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
                               ASTNode* cleanup, const KrtIRValue* resource) {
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
        irgen_guard_cleanup(builder, cleanup, resource);
        if (!irgen_guard_terminated(builder)) {
            KrtIrJump(builder, after);
        }
    }

    /* Pop before catch/finally so an exception from either propagates outward. */
    KrtIrBlockSetCurrent(builder, handler);
    KrtIRValue exception = KrtIrCast(builder, KrtIrLoad(builder, "__krt_exception"), TOKEN_INT64);
    KrtIrCall(builder, "__krt_try_leave", NULL, 0);
    if (clause_count <= 0 || !clauses) {
        irgen_guard_run_cleanup(builder, cleanup, resource);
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
            KrtIRValue exception_ptr = KrtIrCast(builder, exception, TOKEN_UINT64);
            KrtIRValue present = KrtIrCompare(builder, KRT_IR_NE, exception_ptr, KrtIrInteger(0, TOKEN_UINT64));
            KrtIrBranch(builder, present, tag_block, info[i + 1].check);
            KrtIrBlockSetCurrent(builder, tag_block);
            KrtIRValue tag =
                KrtIrLoadPtrSized(builder, exception_ptr, -KRT_IRGEN_HEAP_HEADER_SIZE, KRT_IRGEN_POINTER_SIZE);
            if (info[i].class_root >= 0) {
                KrtIRValue matched = KrtIrImm(builder, 0);
                for (int k = 0; k < builder->layout_count; k++) {
                    if (!irgen_class_derives_from(builder, k, info[i].class_root)) {
                        continue;
                    }
                    KrtIRValue id_value = KrtIrInteger((KrtUInt128)k, TOKEN_INT64);
                    matched = KrtIrOr(builder, matched, KrtIrCompare(builder, KRT_IR_EQ, tag, id_value));
                }
                KrtIrBranch(builder, matched, info[i].body, info[i + 1].check);
            } else {
                KrtIRValue id_value = KrtIrInteger((KrtUInt128)irgen_builtin_tag(info[i].scalar_token), TOKEN_INT64);
                KrtIrBranch(builder, KrtIrCompare(builder, KRT_IR_EQ, tag, id_value), info[i].body, info[i + 1].check);
            }
        }

        KrtIrBlockSetCurrent(builder, info[clause_count].check);
        irgen_guard_run_cleanup(builder, cleanup, resource);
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
        irgen_guard_cleanup(builder, cleanup, resource);
        if (!irgen_guard_terminated(builder)) {
            irgen_exit_statement(builder, pending->target, pending->value);
        }
        KRT_FREE(pending);
    }
    KrtIrBlockSetCurrent(builder, after);
}

static void irgen_stmt_using_statement(KrtIRBuilder* builder, ASTNode* stmt) {
    KrtIRValue resource = krt_ir_generate_expression(builder, stmt->data.using_stmt.resource);
    resource = KrtIrCast(builder, resource, TOKEN_INT64);
    irgen_guarded_body(builder, stmt->data.using_stmt.body, NULL, 0, NULL, &resource);
}

static void irgen_stmt_try_statement(KrtIRBuilder* builder, ASTNode* stmt) {
    ASTNode* cleanup = stmt->data.try_stmt.finally_clause;
    ASTNode** clauses = stmt->data.try_stmt.catch_clauses;
    int clause_count = stmt->data.try_stmt.catch_clause_count;
    if (cleanup && clauses && clause_count > 0) {
        /* The outer finally also protects the catch bodies. */
        ASTNode inner = *stmt;
        inner.data.try_stmt.finally_clause = NULL;
        irgen_guarded_body(builder, &inner, NULL, 0, cleanup->data.finally_clause.finally_block, NULL);
    } else {
        irgen_guarded_body(builder, stmt->data.try_stmt.try_block, clauses, clause_count,
                           cleanup ? cleanup->data.finally_clause.finally_block : NULL, NULL);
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

    if (!stmt->data.variable_decl.is_array && !is_c_style_array && !stmt->data.variable_decl.value &&
        !KrtSourceIsPointer(stmt->resolved_type) && stmt->data.variable_decl.template_instantiation_type) {
        int layout_size = KrtIrLayoutGetSize(builder, stmt->data.variable_decl.template_instantiation_type);
        if (layout_size > 0 && KrtIrLayoutIsStruct(builder, stmt->data.variable_decl.template_instantiation_type)) {
            /* Struct locals are values: the slot holds the address of a
             * layout-sized object, matching how member access dereferences it. */
            KrtIrAlloc(builder, ir_slot);
            KrtIRValue object = irgen_allocate_memory(builder, KrtIrImm(builder, layout_size));
            KrtIrStore(builder, ir_slot, object);
            return;
        }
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
                irgen_value_for_type(builder, stmt->data.variable_decl.value, irgen_var_declared_type(stmt));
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
    if (!global || global->has_initializer || ((!init || init->type == AST_NULL) && !size)) {
        return false;
    }

    KrtIRValue value = {0};
    if (!initialize) {
        if (array || !irgen_numeric_constant(init, &value)) {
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
    if (array && init && init->type == AST_ARRAY_LITERAL) {
        value = irgen_typed_array_literal(builder, init, type);
    } else if (array && !init) {
        value = irgen_allocate_array(builder, size, type);
    } else {
        value = irgen_value_for_type(builder, init, type);
    }
    KrtIrStore(builder, storage, value);
    return false;
}

/* A bare field name denotes the class's storage even when a top-level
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
    KrtIrFunctionSetEntry(builder, function);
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
    KrtIRFunction* func =
        irgen_create_function(builder, func_name, params, stmt->data.function_decl.parameter_count,
                              irgen_function_decl_return_type(stmt));

    if (strcmp(stmt->data.function_decl.name, "main") == 0) {
        builder->module->main_function = func;
    }

    KrtIRFunction* saved_func = builder->current_function;
    KrtIRBasicBlock* saved_block = builder->current_block;
    builder->current_function = func;

    KrtIrFunctionSetEntry(builder, func);
    KRT_IRGEN_SAFE_FREE(params);

    KrtIRBasicBlock* entry = func->entry_block;
    if (!entry || entry->first_inst || entry->next) {
        entry = irgen_create_block(builder, "entry");
        KrtIrBlockSetCurrent(builder, entry);
    } else {
        builder->current_block = entry;
    }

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

    ASTNode** constraints = stmt->data.class_decl.constraints;
    int constraint_count = stmt->data.class_decl.constraint_count;

    if (constraint_count > 0 && constraints) {
        for (int i = 0; i < constraint_count; i++) {
            ASTNode* constraint = constraints[i];
            if (!constraint || constraint->type != AST_GENERIC_CONSTRAINT) {
                continue;
            }

            const char* param_name = constraint->data.generic_constraint.param_name;
            const char* constraint_type = constraint->data.generic_constraint.constraint_type;

            if (param_name && constraint_type) {
                char check_func_name[128];
                snprintf(check_func_name, sizeof(check_func_name), "__check_constraint_%s_%s_%s",
                         stmt->data.class_decl.name, param_name, constraint_type);

                KrtIRFunction* check_func = irgen_create_function(builder, check_func_name, NULL, 0, TOKEN_VOID);
                KrtIrFunctionSetEntry(builder, check_func);

                KrtIRBasicBlock* entry = irgen_create_block(builder, "entry");
                KrtIrBlockSetCurrent(builder, entry);
                KrtIrReturn(builder, KRT_IMM_ZERO(builder));
            }
        }
    }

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
                if (member->type == AST_STATIC_FUNCTION_DECLARATION) {
                    krt_ir_generate_statement(builder, member);
                } else if (member->type == AST_CONSTRUCTOR_DECLARATION) {
                    KrtIRParam* params = NULL;
                    int pc = member->data.constructor_decl.parameter_count;
                    if (pc >= 0) {
                        params = (KrtIRParam*)KRT_CALLOC((pc + 1), sizeof(KrtIRParam));
                        if (params) {
                            params[0].name = "this";
                            params[0].type = TOKEN_UINT64;
                            for (int j = 0; j < pc; j++) {
                                params[j + 1].name = member->data.constructor_decl.parameters[j];
                                params[j + 1].type = member->function_type
                                                         ? KrtSourceAbiStorage(member->function_type->parameters[j])
                                                         : member->data.constructor_decl.parameter_types[j];
                                params[j + 1].is_array =
                                    member->function_type && member->function_type->parameters[j].is_array_parameter;
                            }
                        }
                    }
                    char* mangled = name_mangle_constructor(stmt->data.class_decl.name, pc);
                    KrtIRFunction* func = irgen_create_function(builder, mangled, params, pc + 1, TOKEN_VOID);
                    KrtIrFunctionSetEntry(builder, func);
                    KRT_IRGEN_FREE(params);

                    KrtIRBasicBlock* entry_block = func->entry_block;
                    if (!entry_block || entry_block->first_inst || entry_block->next) {
                        entry_block = irgen_create_block(builder, "entry");
                        KrtIrBlockSetCurrent(builder, entry_block);
                    } else {
                        builder->current_block = entry_block;
                    }

                    if (stmt->data.class_decl.base_class && stmt->data.class_decl.base_class->type == AST_IDENTIFIER &&
                        member->data.constructor_decl.has_base_call) {
                        const char* base_class_name = stmt->data.class_decl.base_class->data.identifier_name;
                        int base_argc = member->data.constructor_decl.base_argument_count;
                        KrtIRValue* cargs = KRT_IRGEN_ALLOC_ARGS(base_argc + 1);
                        if (cargs) {
                            KRT_IRGEN_SET_ARG(cargs, 0, KrtIrArg(builder, 0));
                            for (int j = 0; j < base_argc; j++) {
                                KRT_IRGEN_SET_ARG(cargs, j + 1,
                                                  krt_ir_generate_expression(
                                                      builder, member->data.constructor_decl.base_arguments[j]));
                            }
                            char* base_ctor = name_mangle_constructor(base_class_name, base_argc);
                            if (base_ctor) {
                                KrtIrCall(builder, base_ctor, cargs, base_argc + 1);
                                KRT_IRGEN_FREE(base_ctor);
                            }
                            KRT_IRGEN_FREE(cargs);
                        }
                    }

                    for (int j = 0; j < pc; j++) {
                        KrtTokenType ptype = member->function_type
                                                 ? KrtSourceStorage(member->function_type->parameters[j])
                                                 : member->data.constructor_decl.parameter_types[j];
                        bool parr = member->function_type && member->function_type->parameters[j].is_array_parameter;
                        KrtIrVarTypePushParameter(builder, member->data.constructor_decl.parameters[j], (int)ptype,
                                                  parr);
                    }
                    krt_ir_generate_block(builder, member->data.constructor_decl.body);
                    KrtIrVarTypeTruncate(builder, member_saved_types);
                    KrtIrReturn(builder, KRT_IMM_ZERO(builder));
                    KRT_IRGEN_FREE(mangled);
                } else if (member->type == AST_DESTRUCTOR_DECLARATION) {
                    KrtIRParam* params = (KrtIRParam*)KRT_CALLOC(1, sizeof(KrtIRParam));
                    if (params) {
                        params[0].name = "this";
                        params[0].type = TOKEN_UINT64;
                    }
                    char* mangled = krt_ir_mangle_static_member(stmt->data.class_decl.name, "destructor");
                    KrtIRFunction* func = irgen_create_function(builder, mangled, params, 1, TOKEN_VOID);
                    KrtIrFunctionSetEntry(builder, func);
                    KRT_IRGEN_FREE(params);

                    KrtIRBasicBlock* entry_block = func->entry_block;
                    if (!entry_block || entry_block->first_inst || entry_block->next) {
                        entry_block = irgen_create_block(builder, "entry");
                        KrtIrBlockSetCurrent(builder, entry_block);
                    } else {
                        builder->current_block = entry_block;
                    }

                    krt_ir_generate_block(builder, member->data.destructor_decl.body);
                    KrtIrReturn(builder, KRT_IMM_ZERO(builder));
                    KRT_IRGEN_FREE(mangled);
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
                        break;
                    }
                    KrtIRFunction* func =
                        irgen_create_function(builder, mangled, params, pc + 1, irgen_function_decl_return_type(member));
                    KrtIrFunctionSetEntry(builder, func);
                    KRT_IRGEN_FREE(params);

                    KrtIRBasicBlock* entry_block = func->entry_block;
                    if (!entry_block || entry_block->first_inst || entry_block->next) {
                        entry_block = irgen_create_block(builder, "entry");
                        KrtIrBlockSetCurrent(builder, entry_block);
                    } else {
                        builder->current_block = entry_block;
                    }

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
                    krt_ir_generate_block(builder, member->data.function_decl.body);
                    KrtIrVarTypeTruncate(builder, member_saved_types);
                    int has_return = krt_ir_check_has_return(member->data.function_decl.body);
                    if (!has_return) {
                        KrtIrReturn(builder, KRT_IMM_ZERO(builder));
                    }
                    KRT_IRGEN_FREE(mangled);
                } else if (member->type == AST_STATIC_VARIABLE_DECLARATION) {
                    krt_ir_generate_statement(builder, member);
                } else if (member->type == AST_CLASS_DECLARATION) {
                    krt_ir_generate_statement(builder, member);
                } else if (member->type == AST_PROPERTY_DECLARATION) {
                    if (member->data.property_decl.is_auto_property) {
                        const char* class_name = stmt->data.class_decl.name;
                        const char* prop_name = member->data.property_decl.name;
                        const char* field_name = member->data.property_decl.backing_field_name;
                        KrtTokenType prop_type = member->data.property_decl.type;

                        if (member->data.property_decl.getter) {
                            KrtIRParam* params = (KrtIRParam*)KRT_CALLOC(1, sizeof(KrtIRParam));
                            if (params) {
                                params[0].name = "this";
                                params[0].type = TOKEN_UINT64;

                                char getter_name[256];
                                snprintf(getter_name, sizeof(getter_name), "%s_get_%s", class_name, prop_name);

                                KrtIRFunction* func = irgen_create_function(builder, getter_name, params, 1, prop_type);
                                KrtIrFunctionSetEntry(builder, func);

                                KrtIRBasicBlock* entry_block = irgen_create_block(builder, "entry");
                                KrtIrBlockSetCurrent(builder, entry_block);

                                if (field_name) {
                                    KrtIRValue field_val = KrtIrLoad(builder, field_name);
                                    KrtIrReturn(builder, field_val);
                                } else {
                                    KrtIrReturn(builder, KRT_IMM_ZERO(builder));
                                }

                                KRT_IRGEN_FREE(params);
                            }
                        }

                        if (member->data.property_decl.setter) {
                            KrtIRParam* params = (KrtIRParam*)KRT_CALLOC(2, sizeof(KrtIRParam));
                            if (params) {
                                params[0].name = "this";
                                params[0].type = TOKEN_UINT64;
                                params[1].name = "value";
                                params[1].type = prop_type;

                                char setter_name[256];
                                snprintf(setter_name, sizeof(setter_name), "%s_set_%s", class_name, prop_name);

                                KrtIRFunction* func =
                                    irgen_create_function(builder, setter_name, params, 2, TOKEN_VOID);
                                KrtIrFunctionSetEntry(builder, func);

                                KrtIRBasicBlock* entry_block = irgen_create_block(builder, "entry");
                                KrtIrBlockSetCurrent(builder, entry_block);

                                if (field_name) {
                                    KrtIRValue value_val = KrtIrArg(builder, 1);
                                    KrtIrStore(builder, field_name, value_val);
                                }
                                KrtIrReturn(builder, KRT_IMM_ZERO(builder));

                                KRT_IRGEN_FREE(params);
                            }
                        }
                    }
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
                krt_ir_generate_statement(builder, member);
            } else if (member && member->type == AST_PROPERTY_DECLARATION) {
                if (member->data.property_decl.is_auto_property) {
                    const char* class_name = stmt->data.class_decl.name;
                    const char* prop_name = member->data.property_decl.name;
                    const char* field_name = member->data.property_decl.backing_field_name;
                    KrtTokenType prop_type = member->data.property_decl.type;

                    if (member->data.property_decl.getter) {
                        KrtIRParam* params = (KrtIRParam*)KRT_CALLOC(1, sizeof(KrtIRParam));
                        if (params) {
                            params[0].name = "this";
                            params[0].type = TOKEN_UINT64;

                            char getter_name[256];
                            snprintf(getter_name, sizeof(getter_name), "%s_get_%s", class_name, prop_name);

                            KrtIRFunction* func = irgen_create_function(builder, getter_name, params, 1, prop_type);
                            KrtIrFunctionSetEntry(builder, func);

                            KrtIRBasicBlock* entry_block = irgen_create_block(builder, "entry");
                            KrtIrBlockSetCurrent(builder, entry_block);

                            if (field_name) {
                                KrtIRValue field_val = KrtIrLoad(builder, field_name);
                                KrtIrReturn(builder, field_val);
                            } else {
                                KrtIrReturn(builder, KRT_IMM_ZERO(builder));
                            }

                            KRT_IRGEN_FREE(params);
                        }
                    }

                    if (member->data.property_decl.setter) {
                        KrtIRParam* params = (KrtIRParam*)KRT_CALLOC(2, sizeof(KrtIRParam));
                        if (params) {
                            params[0].name = "this";
                            params[0].type = TOKEN_UINT64;
                            params[1].name = "value";
                            params[1].type = prop_type;

                            char setter_name[256];
                            snprintf(setter_name, sizeof(setter_name), "%s_set_%s", class_name, prop_name);

                            KrtIRFunction* func = irgen_create_function(builder, setter_name, params, 2, TOKEN_VOID);
                            KrtIrFunctionSetEntry(builder, func);

                            KrtIRBasicBlock* entry_block = irgen_create_block(builder, "entry");
                            KrtIrBlockSetCurrent(builder, entry_block);

                            if (field_name) {
                                KrtIRValue value_val = KrtIrArg(builder, 1);
                                KrtIrStore(builder, field_name, value_val);
                            }
                            KrtIrReturn(builder, KRT_IMM_ZERO(builder));

                            KRT_IRGEN_FREE(params);
                        }
                    }
                }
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
        mangled_name = name_mangle_function(NULL, function_name, stmt->data.static_function_decl.parameter_types, pc);
    }
    if (mangled_name) {
        function_name = mangled_name;
    }

    KrtIRFunction* func =
        irgen_create_function(builder, function_name, params, stmt->data.static_function_decl.parameter_count,
                              irgen_function_decl_return_type(stmt));
    KrtIRFunction* saved_func = builder->current_function;
    KrtIRBasicBlock* saved_block = builder->current_block;
    KrtIrFunctionSetEntry(builder, func);
    KRT_IRGEN_SAFE_FREE(params);

    KrtIRBasicBlock* entry = func->entry_block;
    if (!entry || entry->first_inst || entry->next) {
        entry = irgen_create_block(builder, "entry");
        KrtIrBlockSetCurrent(builder, entry);
    } else {
        builder->current_block = entry;
    }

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
        if (!store.resolved_type.token) {
            store.resolved_type.token = KrtIrArrayElementType(builder, access.data.array_access.array);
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
    case AST_RETURN_STATEMENT:
        irgen_exit_statement(
            builder, NULL,
            irgen_value_for_type(builder, stmt->data.return_stmt.value, builder->current_function->return_type));
        break;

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
        krt_ir_generate_print(builder, stmt->data.print_stmt.values, stmt->data.print_stmt.value_count,
                              stmt->data.print_stmt.has_newline);
        break;

    case AST_CALL:
        krt_ir_generate_expression(builder, stmt);
        break;

    case AST_STATIC_METHOD_CALL:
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
    case AST_LOCK_STATEMENT:
        return irgen_stmt_lock_statement(builder, stmt);
        break;
    case AST_FIXED_STATEMENT:
        return irgen_stmt_fixed_statement(builder, stmt);
        break;
    case AST_USING_STATEMENT:
        return irgen_stmt_using_statement(builder, stmt);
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
        irgen_static_variable(builder, stmt, false);
        return;
        break;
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
        KrtIRFunction* function = irgen_create_function(builder, mangled ? mangled : name, params, count,
                                                        irgen_function_decl_return_type(stmt));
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

        for (int i = 0; i < ast->data.block.statement_count; i++) {
            ASTNode* stmt = ast->data.block.statements[i];
            if (stmt->type == AST_BLOCK) {
                continue;
            }
            if (stmt->type != AST_FUNCTION_DECLARATION && stmt->type != AST_STATIC_FUNCTION_DECLARATION &&
                stmt->type != AST_CLASS_DECLARATION && stmt->type != AST_VARIABLE_DECLARATION &&
                stmt->type != AST_STATIC_VARIABLE_DECLARATION && stmt->type != AST_NAMESPACE_DECLARATION) {
                krt_ir_ensure_main_entry(builder);
                krt_ir_generate_statement(builder, stmt);
            }
        }
    } else {
        krt_ir_ensure_main_entry(builder);
        krt_ir_generate_statement(builder, ast);
    }

    if (builder->current_function) {
        int has_main_code = 0;
        if (ast->type == AST_BLOCK || ast->type == AST_PROGRAM) {
            for (int i = 0; i < ast->data.block.statement_count; i++) {
                ASTNode* s = ast->data.block.statements[i];
                if (s->type != AST_FUNCTION_DECLARATION && s->type != AST_STATIC_FUNCTION_DECLARATION &&
                    s->type != AST_CLASS_DECLARATION && s->type != AST_NAMESPACE_DECLARATION) {
                    has_main_code = 1;
                    break;
                }
            }
        } else {
            has_main_code = 1;
        }

        if (has_main_code) {
            int has_return = 0;
            if (ast->type == AST_BLOCK || ast->type == AST_PROGRAM) {
                for (int i = 0; i < ast->data.block.statement_count; i++) {
                    ASTNode* s = ast->data.block.statements[i];
                    if (s->type != AST_FUNCTION_DECLARATION && s->type != AST_STATIC_FUNCTION_DECLARATION &&
                        s->type != AST_CLASS_DECLARATION && s->type != AST_NAMESPACE_DECLARATION) {
                        if (krt_ir_check_has_return(s)) {
                            has_return = 1;
                            break;
                        }
                    }
                }
            }
            if (!has_return && ast->type != AST_RETURN_STATEMENT) {
                KrtIrReturn(builder, KRT_IMM_ZERO(builder));
            }
        }
    }

    if (ast->type == AST_PROGRAM) {
        builder->initializer_program = NULL;
    }
    return true;
}

static void krt_ir_generate_print(KrtIRBuilder* builder, ASTNode** values, int count, bool has_newline) {
    if (!values || count <= 0) {
        return;
    }

    for (int i = 0; i < count; i++) {
        if (!values[i]) {
            continue;
        }
        KrtIRValue value = krt_ir_generate_expression(builder, values[i]);

        char print_func[64];
        snprintf(print_func, sizeof(print_func), "KrtPrint%s", has_newline && i == count - 1 ? "Line" : "");

        KrtIRValue* print_args = KRT_IRGEN_ALLOC_ARGS(1);
        if (print_args) {
            KRT_IRGEN_SET_ARG(print_args, 0, value);
            KrtIrCall(builder, print_func, print_args, 1);
            KRT_IRGEN_FREE(print_args);
        }
    }
}

static KrtIRValue convert_to_string_if_needed(KrtIRBuilder* builder, ASTNode* expr_node, KrtIRValue value) {
    if (!expr_node || !builder) {
        return value;
    }
    if (KrtIrExprIsString(builder, expr_node)) {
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
