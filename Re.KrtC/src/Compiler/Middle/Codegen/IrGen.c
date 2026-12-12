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

static KrtIRValue krt_ir_generate_expression(KrtIRBuilder* builder, ASTNode* expr);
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
#define KRT_IRGEN_MMAP_SHARED 3
#define KRT_IRGEN_MMAP_ANONYMOUS 0x22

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
static KrtTokenType irgen_array_expression_element_type(KrtIRBuilder* builder, ASTNode* expr) {
    if (!expr || KrtSourceIsPointer(expr->resolved_type)) {
        return TOKEN_EOF;
    }
    if (expr->type == AST_NEW_ARRAY_EXPRESSION) {
        return expr->data.new_array_expr.type_token;
    }
    if (expr->type == AST_ARRAY_LITERAL && expr->data.array_literal.element_count > 0 &&
        expr->data.array_literal.elements && expr->data.array_literal.elements[0]) {
        return KrtSourceStorage(expr->data.array_literal.elements[0]->resolved_type);
    }
    if (expr->type == AST_MEMBER_ACCESS && expr->data.member_access.resolved_is_array) {
        return expr->resolved_type.token;
    }
    if (expr->type == AST_IDENTIFIER && builder) {
        int token = 0, is_array = 0;
        if (KrtIrVarTypeFind(builder, expr->data.identifier_name, &token, &is_array)) {
            return is_array ? (KrtTokenType)token : TOKEN_EOF;
        }
        if (builder->semantic_analyzer) {
            KrtTokenType variable_type = TOKEN_EOF;
            bool variable_is_array = false;
            if (symbol_table_query_var_type((SymbolTable*)builder->semantic_analyzer, expr->data.identifier_name,
                                            &variable_type, &variable_is_array) &&
                variable_is_array) {
                return variable_type;
            }
        }
    }
    if (expr->type == AST_TERNARY_OPERATION) {
        ASTNode* left_expr = expr->data.ternary_op.true_value;
        ASTNode* right_expr = expr->data.ternary_op.false_value;
        KrtTokenType left = irgen_array_expression_element_type(builder, left_expr);
        KrtTokenType right = irgen_array_expression_element_type(builder, right_expr);
        if (left == right || (right_expr && right_expr->type == AST_NULL)) {
            return left;
        }
        if (left_expr && left_expr->type == AST_NULL) {
            return right;
        }
    }
    return TOKEN_EOF;
}

static KrtTokenType irgen_array_element_type(KrtIRBuilder* builder, ASTNode* expr) {
    if (!expr) {
        return TOKEN_EOF;
    }
    if (expr->resolved_type.pointer_depth) {
        KrtSourceType element = expr->resolved_type;
        element.pointer_depth--;
        return KrtSourceStorage(element);
    }
    KrtTokenType element = irgen_array_expression_element_type(builder, expr);
    if (element == TOKEN_EOF && expr->resolved_type.token == TOKEN_TYPE_STRING) {
        return TOKEN_CHAR;
    }
    return element;
}

static int irgen_array_element_size(KrtIRBuilder* builder, ASTNode* array_expr) {
    return irgen_size_from_token(irgen_array_element_type(builder, array_expr));
}

/* Only compiler-allocated arrays carry a length header before the data.  A
 * view over a caller-supplied buffer (`(T[])ptr`) does not, so reading that
 * header would fault. */
static int irgen_array_is_managed(KrtIRBuilder* builder, ASTNode* expr) {
    if (!expr) {
        return 1;
    }
    if (expr->type == AST_CAST_EXPRESSION) {
        return 0;
    }
    if (expr->type == AST_IDENTIFIER) {
        return !KrtIrVarTypeIsUnmanaged(builder, expr->data.identifier_name);
    }
    if (expr->type == AST_TERNARY_OPERATION) {
        return irgen_array_is_managed(builder, expr->data.ternary_op.true_value) &&
               irgen_array_is_managed(builder, expr->data.ternary_op.false_value);
    }
    return 1;
}

static KrtIRValue irgen_checked_array_index(KrtIRBuilder* builder, KrtIRValue base, KrtIRValue index,
                                            ASTNode* array_expr, ASTNode* index_expr) {
    if (array_expr->resolved_type.pointer_depth || !irgen_array_is_managed(builder, array_expr)) {
        return KrtIrCast(builder, index, TOKEN_UINT64);
    }
    if (irgen_array_expression_element_type(builder, array_expr) == TOKEN_EOF) {
        /* The element type is unknown, so the bounds check cannot be built. */
        KrtError("array element type is unknown; bounds check skipped");
        return KrtIrCast(builder, index, TOKEN_UINT64);
    }

    KrtTokenType index_type = KrtSourceStorage(index_expr->resolved_type);
    bool is_unsigned = KrtTokenIsUnsigned(index_type) || index_type == TOKEN_CHAR || index_type == TOKEN_BOOL;
    KrtTokenType compare_type = is_unsigned ? TOKEN_UINT128 : TOKEN_INT128;
    KrtIRValue wide_index = KrtIrCast(builder, index, compare_type);

    char fail_label[64], valid_label[64];
    int id = builder->label_counter++;
    snprintf(fail_label, sizeof(fail_label), "array_bounds_fail_%d", id);
    snprintf(valid_label, sizeof(valid_label), "array_bounds_valid_%d", id);
    KrtIRBasicBlock* fail = KrtIrBlockCreate(builder, fail_label);
    KrtIRBasicBlock* valid = KrtIrBlockCreate(builder, valid_label);

    KrtIRValue in_bounds;
    if (!is_unsigned) {
        KrtIRValue nonnegative = KrtIrCompare(builder, KRT_IR_GE, wide_index, KrtIrInteger(0, TOKEN_INT128));
        KrtIRValue length = KrtIrCast(builder, KrtIrLoadPtr(builder, base, -KRT_IRGEN_HEAP_HEADER_SIZE), compare_type);
        KrtIRValue below_length = KrtIrCompare(builder, KRT_IR_LT, wide_index, length);
        in_bounds = KrtIrAnd(builder, nonnegative, below_length);
    } else {
        KrtIRValue length = KrtIrCast(builder, KrtIrLoadPtr(builder, base, -KRT_IRGEN_HEAP_HEADER_SIZE), compare_type);
        in_bounds = KrtIrCompare(builder, KRT_IR_LT, wide_index, length);
    }
    KrtIrBranch(builder, in_bounds, valid, fail);

    KrtIrBlockSetCurrent(builder, fail);
    KrtIRValue exit_status[1] = {KrtIrImm(builder, KRT_IRGEN_EXIT_CODE_BOUNDS)};
    KrtIrSyscall(builder, KrtIrImm(builder, KRT_IRGEN_SYSCALL_EXIT), exit_status, 1);
    KrtIrJump(builder, fail);

    KrtIrBlockSetCurrent(builder, valid);
    return KrtIrCast(builder, wide_index, TOKEN_UINT64);
}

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
static void irgen_collect_classes(ASTNode* node);
static char* krt_ir_mangle_call_function_name(KrtIRBuilder* builder, const char** ns_path, const char* base_name,
                                              ASTNode** call_args, int arg_count);
static int irgen_class_id(const char* name);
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
        KrtIRBasicBlock* valid = KrtIrBlockCreate(builder, valid_label);
        KrtIRBasicBlock* fail = KrtIrBlockCreate(builder, fail_label);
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
    KrtIRValue mmap_args[6] = {KrtIrImm(builder, 0),  total_size,
                               KrtIrImm(builder, KRT_IRGEN_MMAP_SHARED),
                               KrtIrImm(builder, KRT_IRGEN_MMAP_ANONYMOUS),
                               KrtIrImm(builder, -1), KrtIrImm(builder, 0)};
    KrtIRValue allocation = KrtIrSyscall(builder, KrtIrImm(builder, KRT_IRGEN_SYSCALL_MMAP), mmap_args, 6);

    KrtIRBasicBlock* success_block = KrtIrBlockCreate(builder, success_label);
    KrtIRBasicBlock* failure_block = KrtIrBlockCreate(builder, failure_label);
    KrtIRBasicBlock* end_block = KrtIrBlockCreate(builder, end_label);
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
    KrtIRBasicBlock* valid = KrtIrBlockCreate(builder, valid_label);
    KrtIRBasicBlock* end = KrtIrBlockCreate(builder, end_label);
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

    KrtIRBasicBlock* free_block = KrtIrBlockCreate(builder, free_label);
    KrtIRBasicBlock* end_block = KrtIrBlockCreate(builder, end_label);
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



/* ---- class hierarchy registry (built from the AST) ------------------------
 * The first header word is a class/box tag or an array length. The second
 * always holds the mapping size needed by delete.
 * A virtual call compares the id with every class that can be behind the
 * static type and calls the matching implementation. */

typedef struct {
    const char* name;
    const char* base;
    int kind;
    int id;
} IrgenClassInfo;

static IrgenClassInfo g_irgen_classes[512];
static int g_irgen_class_count;

static void irgen_collect_classes(ASTNode* node) {
    if (!node) {
        return;
    }
    if (node->type == AST_PROGRAM || node->type == AST_BLOCK) {
        for (int i = 0; i < node->data.block.statement_count; i++) {
            irgen_collect_classes(node->data.block.statements[i]);
        }
        return;
    }
    if (node->type == AST_NAMESPACE_DECLARATION) {
        irgen_collect_classes(node->data.namespace_decl.body);
        return;
    }
    if (node->type == AST_CLASS_DECLARATION && g_irgen_class_count < 512) {
        IrgenClassInfo* info = &g_irgen_classes[g_irgen_class_count];
        info->name = node->data.class_decl.name;
        info->kind = node->data.class_decl.declaration_kind;
        info->base = NULL;
        if (node->data.class_decl.base_class &&
            node->data.class_decl.base_class->type == AST_IDENTIFIER) {
            info->base = node->data.class_decl.base_class->data.identifier_name;
        }
        info->id = g_irgen_class_count;
                g_irgen_class_count++;
    }
}

static int irgen_class_id(const char* name) {
    if (!name) {
        return -1;
    }
    for (int i = 0; i < g_irgen_class_count; i++) {
        if (g_irgen_classes[i].name && strcmp(g_irgen_classes[i].name, name) == 0) {
            return g_irgen_classes[i].id;
        }
    }
    return -1;
}

static bool irgen_class_derives_from(const char* derived, const char* base) {
    const char* current = derived;
    for (int depth = 0; current && depth < 64; depth++) {
        if (strcmp(current, base) == 0) {
            return true;
        }
        const char* next = NULL;
        for (int i = 0; i < g_irgen_class_count; i++) {
            if (g_irgen_classes[i].name && strcmp(g_irgen_classes[i].name, current) == 0) {
                next = g_irgen_classes[i].base;
                break;
            }
        }
        current = next;
    }
    return false;
}

/* True when `name` is `root` or inherits from it, and the hierarchy is worth a
 * dispatch chain. */
static bool irgen_class_is_in_hierarchy(const char* name, const char* root) {
    return name && root && irgen_class_derives_from(name, root);
}

/* Emits a class-id dispatch chain for an instance call.  The candidates are
 * the static class and every class that inherits from it; the most derived
 * wins.  Returns false when the hierarchy is flat and a direct call is enough. */
static bool irgen_emit_virtual_dispatch(KrtIRBuilder* builder, const char* class_name, const char* method_name,
                                        const char* resolved_mangled, KrtIRValue* iargs, int ac,
                                        KrtIRValue* out_result) {
    int candidates[512];
    int depths[512];
    int count = 0;
    for (int i = 0; i < g_irgen_class_count && count < 512; i++) {
        const char* name = g_irgen_classes[i].name;
        if (!irgen_class_is_in_hierarchy(name, class_name)) {
            continue;
        }
        int depth = 0;
        for (const char* cur = name; cur && depth < 64; depth++) {
            if (strcmp(cur, class_name) == 0) {
                break;
            }
            const char* next = NULL;
            for (int j = 0; j < g_irgen_class_count; j++) {
                if (g_irgen_classes[j].name && strcmp(g_irgen_classes[j].name, cur) == 0) {
                    next = g_irgen_classes[j].base;
                    break;
                }
            }
            cur = next;
        }
        candidates[count] = i;
        depths[count] = depth;
        count++;
    }
    if (count <= 1) {
        return false;
    }
    /* Most derived first. */
    for (int i = 1; i < count; i++) {
        int key = candidates[i];
        int key_depth = depths[i];
        int j = i - 1;
        while (j >= 0 && depths[j] < key_depth) {
            candidates[j + 1] = candidates[j];
            depths[j + 1] = depths[j];
            j--;
        }
        candidates[j + 1] = key;
        depths[j + 1] = key_depth;
    }

    KrtIRValue tag = KrtIrLoadPtrSized(builder, iargs[0], -KRT_IRGEN_HEAP_HEADER_SIZE, 8);
        char slot_name[64];
    snprintf(slot_name, sizeof(slot_name), "__krt_virt_%d", builder->label_counter++);
    KrtIrAlloc(builder, slot_name);

    KrtIRBasicBlock* end_block = KrtIrBlockCreate(builder, "virt_end");
    KrtIRBasicBlock* next_block = KrtIrBlockCreate(builder, "virt_next");

    for (int i = 0; i < count; i++) {
        IrgenClassInfo* info = &g_irgen_classes[candidates[i]];
        char* mangled = NULL;
        const char* fn = NULL;
        if (info->name && strcmp(info->name, class_name) == 0) {
            fn = resolved_mangled;
        } else {
            const char* ns_path[2] = {info->name, NULL};
            mangled = krt_ir_mangle_call_function_name(builder, ns_path, method_name, NULL, 0);
            if (mangled) {
                fn = mangled;
            }
        }
        if (!fn) {
            KRT_IRGEN_FREE(mangled);
            continue;
        }
        KrtIRValue cond = KrtIrCompare(builder, KRT_IR_EQ, tag, KrtIrInteger((KrtUInt128)info->id, TOKEN_INT64));
        KrtIRBasicBlock* call_block = KrtIrBlockCreate(builder, "virt_call");
        KrtIrBranch(builder, cond, call_block, next_block);

        KrtIrBlockSetCurrent(builder, call_block);
        KrtIRValue call_result = KrtIrCall(builder, fn, iargs, ac + 1);
        KrtIrStore(builder, slot_name, call_result);
        KrtIrJump(builder, end_block);
        KRT_IRGEN_FREE(mangled);

        KrtIrBlockSetCurrent(builder, next_block);
        next_block = KrtIrBlockCreate(builder, "virt_next");
    }

    KrtIRValue fallback = KrtIrCall(builder, resolved_mangled, iargs, ac + 1);
    KrtIrStore(builder, slot_name, fallback);
    KrtIrJump(builder, end_block);

    KrtIrBlockSetCurrent(builder, end_block);
    *out_result = KrtIrLoad(builder, slot_name);
    return true;
}

/* Boxed scalars carry a builtin type tag in the first header word;
 * class ids come from the AST registry, so a large offset keeps them apart. */
#define KRT_IRGEN_BUILTIN_TAG_BASE 1000000

static int irgen_builtin_tag(KrtTokenType token) {
    return KRT_IRGEN_BUILTIN_TAG_BASE + (int)token;
}

static KrtIRValue irgen_box_value(KrtIRBuilder* builder, KrtIRValue value) {
    KrtIRValue box = irgen_allocate_memory(builder, KrtIrImm(builder, (double)KRT_IRGEN_POINTER_SIZE));
    KrtIrStorePtrSized(builder, box, 0, value, KRT_IRGEN_POINTER_SIZE);
    return box;
}

/* Tags the box with the value's builtin type. */
static KrtIRValue irgen_box_typed(KrtIRBuilder* builder, KrtIRValue value, KrtTokenType token) {
        KrtIRValue box = irgen_box_value(builder, value);
    KrtIrStorePtrSized(builder, box, -KRT_IRGEN_HEAP_HEADER_SIZE,
                       KrtIrInteger((KrtUInt128)irgen_builtin_tag(token), TOKEN_INT64), 8);
    return box;
}

/* True when `obj` is non-null and its runtime type is `class_name` (or a
 * derivative) or, when class_name is NULL, a box tagged with `builtin_token`.
 * Class instances carry their class id in the header; boxes carry a builtin
 * tag there, so one check covers both. */
static KrtIRValue irgen_type_matches(KrtIRBuilder* builder, KrtIRValue obj, const char* class_name,
                                     KrtTokenType builtin_token) {
    char slot_name[64];
    snprintf(slot_name, sizeof(slot_name), "__krt_match_%d", builder->label_counter++);
    KrtIrAlloc(builder, slot_name);
    KrtIrStore(builder, slot_name, KRT_IMM_ZERO(builder));

    KrtIRBasicBlock* end_block = KrtIrBlockCreate(builder, "match_end");
    KrtIRBasicBlock* next_block = KrtIrBlockCreate(builder, "match_next");
    KrtIRBasicBlock* non_null_block = KrtIrBlockCreate(builder, "match_nonnull");
    KrtIrBranch(builder, KrtIrCompare(builder, KRT_IR_NE, obj, KRT_IMM_ZERO(builder)), non_null_block, end_block);
    KrtIrBlockSetCurrent(builder, non_null_block);

    KrtIRValue tag = KrtIrLoadPtrSized(builder, obj, -KRT_IRGEN_HEAP_HEADER_SIZE, 8);

    if (class_name) {
        for (int i = 0; i < g_irgen_class_count; i++) {
            if (!irgen_class_is_in_hierarchy(g_irgen_classes[i].name, class_name)) {
                continue;
            }
            KrtIRBasicBlock* hit_block = KrtIrBlockCreate(builder, "match_hit");
            KrtIrBranch(builder,
                        KrtIrCompare(builder, KRT_IR_EQ, tag,
                                     KrtIrInteger((KrtUInt128)g_irgen_classes[i].id, TOKEN_INT64)),
                        hit_block, next_block);
            KrtIrBlockSetCurrent(builder, hit_block);
            KrtIrStore(builder, slot_name, KrtIrImm(builder, 1));
            KrtIrJump(builder, end_block);
            KrtIrBlockSetCurrent(builder, next_block);
            next_block = KrtIrBlockCreate(builder, "match_next");
        }
        KrtIrJump(builder, end_block);
    } else {
        KrtIRBasicBlock* hit_block = KrtIrBlockCreate(builder, "match_hit");
        KrtIrBranch(builder,
                    KrtIrCompare(builder, KRT_IR_EQ, tag,
                                 KrtIrInteger((KrtUInt128)irgen_builtin_tag(builtin_token), TOKEN_INT64)),
                    hit_block, end_block);
        KrtIrBlockSetCurrent(builder, hit_block);
        KrtIrStore(builder, slot_name, KrtIrImm(builder, 1));
        KrtIrJump(builder, end_block);
    }

    KrtIrBlockSetCurrent(builder, end_block);
    return KrtIrLoad(builder, slot_name);
}

/* `x as T`: the value when x's runtime class is T or derives from T, null
 * otherwise.  The class id lives in the object header at obj-16. */
static KrtIRValue irgen_as_instance(KrtIRBuilder* builder, KrtIRValue obj, const char* type_name) {
    if (!type_name || irgen_class_id(type_name) < 0) {
        return obj;
    }

    char slot_name[64];
    snprintf(slot_name, sizeof(slot_name), "__krt_as_%d", builder->label_counter++);
    KrtIrAlloc(builder, slot_name);
    KrtIrStore(builder, slot_name, KRT_IMM_ZERO(builder));

    KrtIRBasicBlock* end_block = KrtIrBlockCreate(builder, "as_end");
    KrtIRBasicBlock* next_block = KrtIrBlockCreate(builder, "as_next");

    /* A null operand is a null result; never dereference it. */
    KrtIRBasicBlock* non_null_block = KrtIrBlockCreate(builder, "as_nonnull");
    KrtIrBranch(builder, KrtIrCompare(builder, KRT_IR_NE, obj, KRT_IMM_ZERO(builder)), non_null_block, end_block);
    KrtIrBlockSetCurrent(builder, non_null_block);

    KrtIRValue tag = KrtIrLoadPtrSized(builder, obj, -KRT_IRGEN_HEAP_HEADER_SIZE, 8);

    for (int i = 0; i < g_irgen_class_count; i++) {
        if (!irgen_class_is_in_hierarchy(g_irgen_classes[i].name, type_name)) {
            continue;
        }
        KrtIRValue cond = KrtIrCompare(builder, KRT_IR_EQ, tag, KrtIrInteger((KrtUInt128)g_irgen_classes[i].id, TOKEN_INT64));
        KrtIRBasicBlock* match_block = KrtIrBlockCreate(builder, "as_match");
        KrtIrBranch(builder, cond, match_block, next_block);

        KrtIrBlockSetCurrent(builder, match_block);
        KrtIrStore(builder, slot_name, obj);
        KrtIrJump(builder, end_block);

        KrtIrBlockSetCurrent(builder, next_block);
        next_block = KrtIrBlockCreate(builder, "as_next");
    }

    KrtIrJump(builder, end_block);
    KrtIrBlockSetCurrent(builder, end_block);
    return KrtIrLoad(builder, slot_name);
}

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

static KrtIRValue irgen_null_coalesce(KrtIRBuilder* builder, KrtIRValue left, KrtIRValue right) {
    /* `left ?? right`: keep left unless it is a null reference.  The ARM64
     * backend has no SSA phi nodes, so the two arms merge through a slot. */
    char slot_name[64];
    snprintf(slot_name, sizeof(slot_name), "__krt_coalesce_%d", builder->label_counter++);
    KrtIrAlloc(builder, slot_name);

    char labels[2][32];
    int id = builder->label_counter++;
    snprintf(labels[0], sizeof(labels[0]), "coalesce_has_%d", id);
    snprintf(labels[1], sizeof(labels[1]), "coalesce_null_%d", id);
    KrtIRBasicBlock* has_block = KrtIrBlockCreate(builder, labels[0]);
    KrtIRBasicBlock* null_block = KrtIrBlockCreate(builder, labels[1]);
    KrtIRBasicBlock* end_block = KrtIrBlockCreate(builder, "coalesce_end");

    KrtIrBranch(builder, KrtIrCompare(builder, KRT_IR_NE, left, KRT_IMM_ZERO(builder)), has_block, null_block);

    KrtIrBlockSetCurrent(builder, has_block);
    KrtIrStore(builder, slot_name, left);
    KrtIrJump(builder, end_block);

    KrtIrBlockSetCurrent(builder, null_block);
    KrtIrStore(builder, slot_name, right);
    KrtIrJump(builder, end_block);

    KrtIrBlockSetCurrent(builder, end_block);
    return KrtIrLoad(builder, slot_name);
}

/* `obj?.Member`: null when obj is null, otherwise the ordinary member load.
 * The owning class comes from the semantic pass via resolved_type.type_name. */
static KrtIRValue irgen_null_conditional(KrtIRBuilder* builder, ASTNode* expr) {
    ASTNode* object = expr->data.null_conditional.expression;
    const char* class_name = expr->resolved_type.type_name;
    if (!class_name || !object || object->type != AST_IDENTIFIER) {
        return KRT_IMM_ZERO(builder);
    }

    ASTNode member_expr = *expr;
    member_expr.type = AST_MEMBER_ACCESS;
    member_expr.data.member_access.object = object;
    member_expr.data.member_access.member_name = (char*)expr->data.null_conditional.member_name;
    member_expr.data.member_access.resolved_class_name = (char*)class_name;
    member_expr.data.member_access.resolved_builtin_member = KRT_BUILTIN_MEMBER_NONE;

    KrtIRValue obj = krt_ir_generate_expression(builder, object);

    char slot_name[64];
    snprintf(slot_name, sizeof(slot_name), "__krt_nullcond_%d", builder->label_counter++);
    KrtIrAlloc(builder, slot_name);

    char labels[2][32];
    int id = builder->label_counter++;
    snprintf(labels[0], sizeof(labels[0]), "nullcond_value_%d", id);
    snprintf(labels[1], sizeof(labels[1]), "nullcond_null_%d", id);
    KrtIRBasicBlock* value_block = KrtIrBlockCreate(builder, labels[0]);
    KrtIRBasicBlock* null_block = KrtIrBlockCreate(builder, labels[1]);
    KrtIRBasicBlock* end_block = KrtIrBlockCreate(builder, "nullcond_end");

    KrtIrBranch(builder, KrtIrCompare(builder, KRT_IR_NE, obj, KRT_IMM_ZERO(builder)), value_block, null_block);

    KrtIrBlockSetCurrent(builder, value_block);
    KrtIRValue member = irgen_expr_member_access(builder, &member_expr);
    KrtIrStore(builder, slot_name, member);
    KrtIrJump(builder, end_block);

    KrtIrBlockSetCurrent(builder, null_block);
    KrtIrStore(builder, slot_name, KRT_IMM_ZERO(builder));
    KrtIrJump(builder, end_block);

    KrtIrBlockSetCurrent(builder, end_block);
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

/* 表达式是否浮点类型: 目前以"含浮点类型变量"为锚 —— 字面量单独不成浮点,
 * 与 C# 的双字面量规则有偏差, 但足够支撑 x*2.0 / y+0.5 等常见形态 */
static int irgen_expr_is_float(KrtIRBuilder* builder, ASTNode* node) {
    if (!builder || !node) {
        return 0;
    }
    if (KrtSourceIsPointer(node->resolved_type) ||
        irgen_array_expression_element_type(builder, node) != TOKEN_EOF) {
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

/* 浮点运算的操作数取值: 数字字面量按双精度立即数生成以保留精度，
 * 其他表达式照常求值并在需要时转换为 float64。 */
static KrtIRValue irgen_float_operand(KrtIRBuilder* builder, ASTNode* node) {
    if (node && node->type == AST_NUMBER) {
        return KrtIrImmF(builder, node->data.number_value);
    }
    KrtIRValue value = krt_ir_generate_expression(builder, node);
    return irgen_is_float_token(value.value_type) ? value : KrtIrCast(builder, value, TOKEN_FLOAT64);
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
            return KrtTokenIntegerCommon(left, right);
        }
    }
    case AST_TERNARY_OPERATION: {
        KrtTokenType left = krt_ir_infer_mangle_type(builder, arg->data.ternary_op.true_value);
        KrtTokenType right = krt_ir_infer_mangle_type(builder, arg->data.ternary_op.false_value);
        if (left == right || right == TOKEN_NULL) { return left; }
        if (left == TOKEN_NULL) { return right; }
        if (left == TOKEN_FLOAT64 || right == TOKEN_FLOAT64) { return TOKEN_FLOAT64; }
        if (left == TOKEN_FLOAT32 || right == TOKEN_FLOAT32) { return TOKEN_FLOAT32; }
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

static char* krt_ir_mangle_class_method_name(const char* class_name, const char* method_name, KrtTokenType* param_types,
                                             int param_count) {
    if (!class_name || !method_name) {
        return NULL;
    }
    const char* ns_path[2] = {class_name, NULL};
    return name_mangle_function(ns_path, method_name, param_types, param_count);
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

static bool is_string_expression(KrtIRBuilder* builder, ASTNode* expr) {
    if (!expr) {
        return false;
    }
    if (expr->type == AST_STRING) {
        return true;
    }
    if (expr->type == AST_IDENTIFIER && builder) {
        int tok = 0, is_arr = 0;
        if (KrtIrVarTypeFind(builder, expr->data.identifier_name, &tok, &is_arr)) {
            return (!is_arr) && tok == TOKEN_TYPE_STRING;
        }
        if (builder->semantic_analyzer) {
            KrtTokenType vt = 0;
            bool is_array = false;
            if (symbol_table_query_var_type((SymbolTable*)builder->semantic_analyzer, expr->data.identifier_name, &vt,
                                            &is_array)) {
                return (!is_array) && vt == TOKEN_TYPE_STRING;
            }
        }
        return false;
    }
    if (expr->type == AST_BINARY_OPERATION && expr->data.binary_op.operator == TOKEN_PLUS) {
        return is_string_expression(builder, expr->data.binary_op.left) ||
               is_string_expression(builder, expr->data.binary_op.right);
    }
    return false;
}

static KrtIRValue irgen_synth_strlen(KrtIRBuilder* builder, KrtIRValue s) {
    char nname[64], llabel[64], blabel[64], elabel[64];
    int id = builder->label_counter++;
    snprintf(nname, sizeof(nname), "__slen_%d", id);
    snprintf(llabel, sizeof(llabel), "strlen_check_%d", id);
    snprintf(blabel, sizeof(blabel), "strlen_body_%d", id);
    snprintf(elabel, sizeof(elabel), "strlen_end_%d", id);

    KrtIrAlloc(builder, nname);
    KrtIrStore(builder, nname, KRT_IMM_ZERO(builder));

    KrtIRBasicBlock* check = KrtIrBlockCreate(builder, llabel);
    KrtIRBasicBlock* body = KrtIrBlockCreate(builder, blabel);
    KrtIRBasicBlock* end = KrtIrBlockCreate(builder, elabel);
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
    KrtIRValue la = irgen_synth_strlen(builder, a);
    KrtIRValue lb = irgen_synth_strlen(builder, b);
    KrtIRValue total = KrtIrAdd(builder, KrtIrAdd(builder, la, lb), KrtIrImm(builder, 1));
    KrtIRValue buf = irgen_allocate_memory(builder, total);

    {
        char kn[64], cl[64], bl[64], el[64];
        int id = builder->label_counter++;
        snprintf(kn, sizeof(kn), "__cpa_%d", id);
        snprintf(cl, sizeof(cl), "cpa_chk_%d", id);
        snprintf(bl, sizeof(bl), "cpa_body_%d", id);
        snprintf(el, sizeof(el), "cpa_end_%d", id);
        KrtIrAlloc(builder, kn);
        KrtIrStore(builder, kn, KRT_IMM_ZERO(builder));
        KrtIRBasicBlock* chk = KrtIrBlockCreate(builder, cl);
        KrtIRBasicBlock* bod = KrtIrBlockCreate(builder, bl);
        KrtIRBasicBlock* fin = KrtIrBlockCreate(builder, el);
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
        KrtIRBasicBlock* chk = KrtIrBlockCreate(builder, cl);
        KrtIRBasicBlock* bod = KrtIrBlockCreate(builder, bl);
        KrtIRBasicBlock* fin = KrtIrBlockCreate(builder, el);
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

    KrtIrAlloc(builder, rn);
    KrtIrStore(builder, rn, KrtIrImm(builder, 1));
    KrtIrAlloc(builder, in);
    KrtIrStore(builder, in, KRT_IMM_ZERO(builder));

    KrtIRBasicBlock* chk = KrtIrBlockCreate(builder, c1);
    KrtIRBasicBlock* nulchk = KrtIrBlockCreate(builder, c2);
    KrtIRBasicBlock* step = KrtIrBlockCreate(builder, nb);
    KrtIRBasicBlock* neq = KrtIrBlockCreate(builder, "seq_diff_x");
    KrtIRBasicBlock* end = KrtIrBlockCreate(builder, eb);
    KrtIRBasicBlock* left_check = KrtIrBlockCreate(builder, "seq_left_check");
    KrtIRBasicBlock* right_check = KrtIrBlockCreate(builder, "seq_right_check");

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

static bool irgen_integer_constant(ASTNode* expr, KrtIRValue* result) {
    if (!expr) {
        return false;
    }
    if (expr->type == AST_NUMBER && expr->is_integer_literal) {
        *result = KrtIrInteger(expr->integer_value, krt_ir_infer_mangle_type(NULL, expr));
        return true;
    }
    if (expr->type == AST_CAST_EXPRESSION) {
        if (!irgen_integer_constant(expr->data.cast_expr.expression, result)) {
            return false;
        }
        *result = KrtIrInteger(result->data.integer, expr->data.cast_expr.target_type);
        return true;
    }
    if (expr->type == AST_UNARY_OPERATION) {
        if (!irgen_integer_constant(expr->data.unary_op.operand, result)) {
            return false;
        }
        KrtUInt128 value = result->data.integer;
        if (expr->data.unary_op.operator == TOKEN_MINUS) {
            if (value == ((KrtUInt128)1 << 127)) {
                result->value_type = TOKEN_INT128;
            }
            value = -value;
        } else if (expr->data.unary_op.operator == TOKEN_TILDE) {
            value = ~value;
        } else if (expr->data.unary_op.operator == TOKEN_NOT) {
            value = !value;
            result->value_type = TOKEN_BOOL;
        } else if (expr->data.unary_op.operator != TOKEN_PLUS) {
            return false;
        }
        *result = KrtIrInteger(value, result->value_type);
        return true;
    }
    if (expr->type != AST_BINARY_OPERATION) {
        return false;
    }
    KrtIRValue lhs = {0}, rhs = {0};
    if (!irgen_integer_constant(expr->data.binary_op.left, &lhs) ||
        !irgen_integer_constant(expr->data.binary_op.right, &rhs)) {
        return false;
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
    default:
        return false;
    }
    return KrtIrFoldInteger(op, lhs, rhs, result);
}

static int krt_ir_evaluate_numeric_constant(ASTNode* expr, double* out_value) {
    if (!expr || !out_value) {
        return 0;
    }
    switch (expr->type) {
    case AST_NUMBER:
        *out_value = expr->data.number_value;
        return 1;
    case AST_BOOLEAN:
        *out_value = expr->data.boolean_value ? 1 : 0;
        return 1;
    case AST_BINARY_OPERATION: {
        double left_val, right_val;
        if (krt_ir_evaluate_numeric_constant(expr->data.binary_op.left, &left_val) &&
            krt_ir_evaluate_numeric_constant(expr->data.binary_op.right, &right_val)) {
            switch (expr->data.binary_op.operator) {
            case TOKEN_PLUS:
                *out_value = left_val + right_val;
                return 1;
            case TOKEN_MINUS:
                *out_value = left_val - right_val;
                return 1;
            case TOKEN_MULTIPLY:
                *out_value = left_val * right_val;
                return 1;
            case TOKEN_DIVIDE:
                if (right_val != 0) {
                    *out_value = left_val / right_val;
                    return 1;
                }
                return 0;
            default:
                return 0;
            }
        }
        return 0;
    }
    case AST_UNARY_OPERATION: {
        double val;
        if (krt_ir_evaluate_numeric_constant(expr->data.unary_op.operand, &val)) {
            switch (expr->data.unary_op.operator) {
            case TOKEN_MINUS:
                *out_value = -val;
                return 1;
            default:
                return 0;
            }
        }
        return 0;
    }
    default:
        return 0;
    }
}

static KrtIRValue irgen_address(KrtIRBuilder* builder, ASTNode* operand);

/* Named functions and lambdas use the same callable representation. The
 * first word points at code; a named function has no captured variables. */
static KrtIRValue irgen_function_value(KrtIRBuilder* builder, ASTNode* symbol) {
    KrtIRValue address = irgen_address(builder, symbol);
    KrtIRValue closure = irgen_allocate_memory(builder, KrtIrImm(builder, KRT_IRGEN_POINTER_SIZE));
    KrtIrStorePtrSized(builder, closure, 0, address, KRT_IRGEN_POINTER_SIZE);
    return closure;
}

static KrtIRValue irgen_expr_identifier(KrtIRBuilder* builder, ASTNode* expr) {
    const char* var_name = expr->data.identifier_name;

    /* Inside a lambda, a captured name is loaded from the closure environment
     * that the generated function receives as its first parameter. */
    if (var_name && builder->capture_count > 0) {
        for (int i = 0; i < builder->capture_count; i++) {
            if (builder->capture_names[i] && strcmp(builder->capture_names[i], var_name) == 0) {
                int env_slot = builder->current_function->param_count - 1;
                if (env_slot < 0) {
                    env_slot = 0;
                }
                KrtIRValue env = KrtIrArg(builder, env_slot);
                return KrtIrLoadPtrSized(builder, env, (i + 1) * KRT_IRGEN_POINTER_SIZE, KRT_IRGEN_POINTER_SIZE);
            }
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
    if (current_class && var_name) {
        int field_offset = KrtIrLayoutGetOffset(builder, current_class, var_name);
        if (field_offset >= 0) {
            KrtIRValue this_val = KrtIrArg(builder, 0);
            return irgen_load_field(builder, this_val, current_class, var_name);
        }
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
    return KrtIrImmF(builder, expr->data.number_value);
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

static KrtIRValue irgen_expr_new_expression(KrtIRBuilder* builder, ASTNode* expr) {
    const char* class_name = expr->data.new_expr.class_name;
    int layout_size = KrtIrLayoutGetSize(builder, class_name);
    double alloc_size = (double)layout_size;

    KrtIRValue obj = irgen_allocate_memory(builder, KrtIrImm(builder, alloc_size));
    int class_id = irgen_class_id(class_name);
    if (class_id >= 0) {
        KrtIrStorePtrSized(builder, obj, -KRT_IRGEN_HEAP_HEADER_SIZE,
                           KrtIrInteger((KrtUInt128)class_id, TOKEN_INT64), 8);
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
            KrtIrFunctionCreate(builder, ctor_name, NULL, -1, TOKEN_VOID);
        }

        KrtIRValue* cargs = KRT_IRGEN_ALLOC_ARGS(ac + 1);
        KRT_IRGEN_CHECK_ALLOC(cargs, obj);

        KRT_IRGEN_SET_ARG(cargs, 0, obj);
        for (int i = 0; i < ac; i++) {
            ASTNode call = {.type = AST_CALL, .function_type = expr->function_type};
            call.data.call.arguments = expr->data.new_expr.arguments;
            KRT_IRGEN_SET_ARG(cargs, i + 1, irgen_typed_call_argument(builder, &call, i));
        }
        KrtIrCall(builder, ctor_name, cargs, ac + 1);
        KRT_IRGEN_FREE(cargs);
        KRT_IRGEN_FREE(ctor_name);
    }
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

    KrtIRBasicBlock* rhs_block = KrtIrBlockCreate(builder, lbl_rhs);
    KrtIRBasicBlock* short_block = KrtIrBlockCreate(builder, lbl_false);
    KrtIRBasicBlock* end_block = KrtIrBlockCreate(builder, lbl_end);

    KrtIrAlloc(builder, res_name);

    KrtIRValue lhs = krt_ir_generate_expression(builder, left);
    if (is_or) {
        KrtIrBranch(builder, lhs, short_block, rhs_block);
    } else {
        KrtIrBranch(builder, lhs, rhs_block, short_block);
    }
    KrtIrBlockSetCurrent(builder, rhs_block);
    KrtIRValue rhs = krt_ir_generate_expression(builder, right);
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
    bool is_array =
        argument->type == AST_ARRAY_LITERAL || irgen_array_expression_element_type(builder, argument) != TOKEN_EOF;
    KrtTokenType type = KrtSourceAbiStorage(parameter);
    if (parameter.is_ref || KrtSourceIsPointer(parameter) ||
        (!is_array && (KrtTokenIntegerBits(type) || irgen_is_float_token(type)))) {
        return KrtIrCast(builder, value, type);
    }
    return value;
}

static KrtIRValue irgen_expr_binary_operation(KrtIRBuilder* builder, ASTNode* expr) {
    if (expr->data.binary_op.operator == TOKEN_AND || expr->data.binary_op.operator == TOKEN_OR) {
        return irgen_expr_logical_operation(builder, expr->data.binary_op.left, expr->data.binary_op.right,
                                            expr->data.binary_op.operator == TOKEN_OR);
    }
    bool floating = irgen_binop_is_float(builder, expr);
    KrtIRValue lhs = floating ? irgen_float_operand(builder, expr->data.binary_op.left)
                              : krt_ir_generate_expression(builder, expr->data.binary_op.left);
    if (irgen_may_mutate(expr->data.binary_op.right)) {
        lhs = irgen_capture(builder, lhs);
    }
    KrtIRValue rhs = floating ? irgen_float_operand(builder, expr->data.binary_op.right)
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
        if (expr->data.binary_op.left->type == AST_IDENTIFIER) {
            const char* name = expr->data.binary_op.left->data.identifier_name;
            if (expr->data.binary_op.left->is_ref_binding) {
                KrtTokenType type = KrtSourceStorage(expr->data.binary_op.left->resolved_type);
                KrtIrStorePtrSized(builder, irgen_address(builder, expr->data.binary_op.left), 0,
                                   KrtIrCast(builder, rhs, type), irgen_size_from_token(type));
                return rhs;
            }
            const char* current_class = krt_ir_current_class_context(builder);
            if (current_class) {
                int field_offset = KrtIrLayoutGetOffset(builder, current_class, name);
                if (field_offset >= 0) {
                    KrtIRValue this_val = KrtIrArg(builder, 0);
                    irgen_store_field(builder, this_val, current_class, name, rhs);
                    return rhs;
                }
            }
            KrtIrStore(builder, name, rhs);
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
        bool left_is_string = is_string_expression(builder, expr->data.binary_op.left);
        bool right_is_string = is_string_expression(builder, expr->data.binary_op.right);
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
        if (floating) {
            return KrtIrCompare(builder, KRT_IR_FLT, lhs, rhs);
        }
        return KrtIrCompare(builder, KRT_IR_LT, lhs, rhs);
    case TOKEN_GREATER:
        if (floating) {
            return KrtIrCompare(builder, KRT_IR_FGT, lhs, rhs);
        }
        return KrtIrCompare(builder, KRT_IR_GT, lhs, rhs);
    case TOKEN_EQUAL:
        if (is_string_expression(builder, expr->data.binary_op.left) ||
            is_string_expression(builder, expr->data.binary_op.right)) {
            return irgen_synth_streq(builder, lhs, rhs);
        }
        if (floating) {
            return KrtIrCompare(builder, KRT_IR_FEQ, lhs, rhs);
        }
        return KrtIrCompare(builder, KRT_IR_EQ, lhs, rhs);
    case TOKEN_LESS_EQUAL:
        if (floating) {
            return KrtIrCompare(builder, KRT_IR_FLE, lhs, rhs);
        }
        return KrtIrCompare(builder, KRT_IR_LE, lhs, rhs);
    case TOKEN_GREATER_EQUAL:
        if (floating) {
            return KrtIrCompare(builder, KRT_IR_FGE, lhs, rhs);
        }
        return KrtIrCompare(builder, KRT_IR_GE, lhs, rhs);
    case TOKEN_NOT_EQUAL:
        if (is_string_expression(builder, expr->data.binary_op.left) ||
            is_string_expression(builder, expr->data.binary_op.right)) {
            KrtIRValue eq = irgen_synth_streq(builder, lhs, rhs);
            return KrtIrCompare(builder, KRT_IR_EQ, eq, KRT_IMM_ZERO(builder));
        }
        if (floating) {
            return KrtIrCompare(builder, KRT_IR_FNE, lhs, rhs);
        }
        return KrtIrCompare(builder, KRT_IR_NE, lhs, rhs);
    case TOKEN_NULL_COALESCING:
        return irgen_null_coalesce(builder, lhs, rhs);
    default:
        return lhs;
    }
}
static KrtIRValue irgen_expr_unary_operation(KrtIRBuilder* builder, ASTNode* expr) {
    ASTNode* target = expr->data.unary_op.operand;
    bool memory_update =
        (expr->data.unary_op.operator == TOKEN_INCREMENT || expr->data.unary_op.operator == TOKEN_DECREMENT) &&
        (target->type == AST_POINTER_DEREFERENCE || target->type == AST_ARRAY_ACCESS || target->is_ref_binding);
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
        return irgen_is_float_token(operand.value_type)
                   ? KrtIrFloatBinary(builder, KRT_IR_FSUB, KrtIrImmF(builder, 0.0), operand)
                   : KrtIrSub(builder, KRT_IMM_ZERO(builder), operand);
    case TOKEN_TILDE:
        return KrtIrXor(builder, operand, KrtIrInteger(~(KrtUInt128)0, operand.value_type));
    case TOKEN_NOT:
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
        KrtIRValue array = krt_ir_generate_expression(builder, expr->data.member_access.object);
        KrtIRValue length = KrtIrLoadPtr(builder, array, -KRT_IRGEN_HEAP_HEADER_SIZE);
        return KrtIrTyped(builder, KrtIrCast(builder, length, TOKEN_INT32), TOKEN_INT32);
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
                KrtIRValue closure = expr->data.call.object
                                 ? krt_ir_generate_expression(builder, expr->data.call.object)
                                 : KrtIrLoad(builder, KrtIrVarTypeResolveIRName(builder, expr->data.call.name));
        if (!expr->data.call.object && builder->current_function &&
            !strcmp(KrtIrVarTypeResolveIRName(builder, expr->data.call.name), expr->data.call.name)) {
            for (int i = 0; i < builder->current_function->param_count; i++) {
                if (!strcmp(builder->current_function->params[i].name, expr->data.call.name)) {
                    closure = KrtIrArg(builder, i);
                }
            }
        }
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

    if (expr->data.call.object) {
        if (expr->data.call.object->type == AST_IDENTIFIER) {
            const char* class_name = expr->data.call.object->data.identifier_name;

            char* fallback_mangled = NULL;
            const char* call_func_name = expr->data.call.resolved_mangled_name;
            if (!call_func_name) {
                const char* ns_path[2] = {class_name, NULL};
                fallback_mangled = krt_ir_mangle_call_function_name(
                    builder, ns_path, func_name, expr->data.call.arguments, expr->data.call.argument_count);
                call_func_name = fallback_mangled ? fallback_mangled : func_name;
            }

            if (expr->data.call.is_instance_call) {
                KrtIRValue this_val = krt_ir_generate_expression(builder, expr->data.call.object);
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
                        dispatched = KrtIrTyped(builder, dispatched, KrtSourceStorage(expr->function_type->result));
                    }
                    KRT_IRGEN_SAFE_FREE(iargs);
                    KRT_IRGEN_SAFE_FREE(fallback_mangled);
                    return dispatched;
                }
                KrtIRValue iresult = KrtIrCall(builder, call_func_name, iargs, ac + 1);
                if (expr->function_type) {
                    iresult = KrtIrTyped(builder, iresult, KrtSourceStorage(expr->function_type->result));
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
    const char* call_func_name = expr->data.call.resolved_mangled_name;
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
        KrtIRValue map_args[] = {KrtIrImm(builder, 0), args[0], KrtIrImm(builder, KRT_IRGEN_MMAP_SHARED),
                                 KrtIrImm(builder, KRT_IRGEN_MMAP_ANONYMOUS), KrtIrImm(builder, -1), KrtIrImm(builder, 0)};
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
            result = KrtIrTyped(builder, result, KrtSourceStorage(expr->function_type->result));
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

    KrtIRBasicBlock* true_block = KrtIrBlockCreate(builder, true_label);
    KrtIRBasicBlock* false_block = KrtIrBlockCreate(builder, false_label);
    KrtIRBasicBlock* end_block = KrtIrBlockCreate(builder, end_label);

    KrtIrBranch(builder, cond, true_block, false_block);
    char res_name[64];
    snprintf(res_name, sizeof(res_name), "__ter_%d", builder->label_counter++);
    KrtIrAlloc(builder, res_name);
    bool is_address =
        KrtSourceIsPointer(expr->resolved_type) || irgen_array_expression_element_type(builder, expr) != TOKEN_EOF;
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

    for (int i = 0; i < element_count; i++) {
        KrtIRValue elem_val = krt_ir_generate_expression(builder, expr->data.array_literal.elements[i]);
        if (KrtTokenIntegerBits(element_type) || irgen_is_float_token(element_type)) {
            elem_val = KrtIrCast(builder, elem_val, element_type);
        }
        KrtIrArrayStoreSized(builder, array_ptr, KrtIrImm(builder, i), elem_val, element_size);
    }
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
    index = irgen_checked_array_index(builder, base, index, array_expr, index_expr);
    KrtIRValue offset = index;
    if (element_size != 1) {
        offset = KrtIrMul(builder, index, KrtIrInteger(element_size, TOKEN_UINT64));
    }
    base.value_type = TOKEN_UINT64;
    offset = KrtIrCast(builder, offset, TOKEN_UINT64);
    KrtIRValue address = KrtIrAdd(builder, base, offset);
    KrtTokenType element_type = irgen_array_element_type(builder, expr->data.array_access.array);
    if (!KrtTokenIntegerBits(element_type) && !irgen_is_float_token(element_type) &&
        element_type != TOKEN_BOOL && element_type != TOKEN_CHAR) {
        /* Class and string array elements are full-width references. */
        element_type = TOKEN_UINT64;
    }
    return KrtIrTyped(builder, KrtIrLoadPtrSized(builder, address, 0, element_size), element_type);
}
static KrtIRValue irgen_expr_lambda_expression(KrtIRBuilder* builder, ASTNode* expr) {
    char lambda_name[256];
    if (expr->ir_name) {
        snprintf(lambda_name, sizeof(lambda_name), "%s", expr->ir_name);
    } else {
        snprintf(lambda_name, sizeof(lambda_name), "__lambda_%d", builder->label_counter++);
    }

    int param_count = expr->data.lambda_expr.parameter_count;
    int capture_count = expr->data.lambda_expr.capture_count;
    KrtIRParam* params = (KrtIRParam*)KRT_CALLOC((size_t)(param_count + 1), sizeof(KrtIRParam));
    KRT_IRGEN_CHECK_ALLOC(params, void_val_return());
    for (int i = 0; i < param_count; i++) {
        params[i].name = KRT_STRDUP(expr->data.lambda_expr.parameters[i]);
        params[i].type = TOKEN_INT32;
    }
    params[param_count].name = "__krt_env";
    params[param_count].type = TOKEN_UINT64;
    KrtTokenType lambda_result = TOKEN_INT32;
    if (expr->resolved_type.function && expr->resolved_type.function->result.token) {
        lambda_result = expr->resolved_type.function->result.token;
    }

    KrtIRFunction* lambda_func =
        KrtIrFunctionCreate(builder, lambda_name, params, param_count + 1, lambda_result);
    if (params) {
        for (int i = 0; i < param_count; i++) {
            KRT_FREE(params[i].name);
        }
        KRT_IRGEN_FREE(params);
    }
    if (!lambda_func) {
        return void_val_return();
    }

    KrtIRFunction* saved_func = builder->current_function;
    KrtIRBasicBlock* saved_block = builder->current_block;
    char** saved_capture_names = builder->capture_names;
    int saved_capture_count = builder->capture_count;
    builder->current_function = lambda_func;
    builder->capture_names = (char**)expr->data.lambda_expr.captures;
    builder->capture_count = capture_count;
    KrtIRBasicBlock* lambda_entry = KrtIrBlockCreate(builder, "entry");
    KrtIrBlockSetCurrent(builder, lambda_entry);

    if (expr->data.lambda_expr.expression) {
        KrtIrReturn(builder, krt_ir_generate_expression(builder, expr->data.lambda_expr.expression));
    } else if (expr->data.lambda_expr.body) {
        krt_ir_generate_statement(builder, expr->data.lambda_expr.body);
        if (!krt_ir_check_has_return(expr->data.lambda_expr.body)) {
            KrtIrReturn(builder, KRT_IMM_ZERO(builder));
        }
    }

    builder->current_function = saved_func;
    builder->current_block = saved_block;
    builder->capture_names = saved_capture_names;
    builder->capture_count = saved_capture_count;

    /* The value is a closure object: word 0 is the code pointer, the rest are
     * the captured values (evaluated here, in the enclosing scope). */
    KrtIRValue closure =
        irgen_allocate_memory(builder, KrtIrImm(builder, (double)(KRT_IRGEN_POINTER_SIZE * (capture_count + 1))));
    KrtIrStorePtrSized(builder, closure, 0, KrtIrLoad(builder, lambda_name), KRT_IRGEN_POINTER_SIZE);
    for (int i = 0; i < capture_count; i++) {
        ASTNode ref = {.type = AST_IDENTIFIER, .line = expr->line, .col = expr->col};
        ref.data.identifier_name = (char*)expr->data.lambda_expr.captures[i];
        KrtIRValue captured = krt_ir_generate_expression(builder, &ref);
        KrtIrStorePtrSized(builder, closure, (i + 1) * KRT_IRGEN_POINTER_SIZE, captured,
                           KRT_IRGEN_POINTER_SIZE);
    }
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
            result = irgen_synth_strcat(builder, result,
                                         KrtIrStringConst(builder, expr->data.interpolated_string.string_parts[part_idx]));
            part_idx++;
        }
    }
    return result;
}
static KrtIRValue irgen_expr_tuple_expression(KrtIRBuilder* builder, ASTNode* expr) {
    int count = expr->data.tuple_expr.element_count;
    KrtIRValue tuple_ptr = irgen_allocate_memory(builder, KrtIrImm(builder, count * KRT_IRGEN_POINTER_SIZE));
    for (int i = 0; i < count; i++) {
        KrtIrStorePtrSized(builder, tuple_ptr, i * KRT_IRGEN_POINTER_SIZE,
                           krt_ir_generate_expression(builder, expr->data.tuple_expr.elements[i]), 8);
    }
    return tuple_ptr;
}
/* Unboxing: a cast from object to a scalar checks the box tag and loads the
 * payload; a mismatched box yields zero. */
static KrtIRValue irgen_unbox_value(KrtIRBuilder* builder, KrtIRValue box, KrtTokenType target) {
        KrtIRValue tag = KrtIrLoadPtrSized(builder, box, -KRT_IRGEN_HEAP_HEADER_SIZE, 8);
    KrtIRValue payload = KrtIrLoadPtrSized(builder, box, 0, KRT_IRGEN_POINTER_SIZE);

    char slot_name[64];
    snprintf(slot_name, sizeof(slot_name), "__krt_unbox_%d", builder->label_counter++);
    KrtIrAlloc(builder, slot_name);
    KrtIrStore(builder, slot_name, KRT_IMM_ZERO(builder));

    KrtIRBasicBlock* ok_block = KrtIrBlockCreate(builder, "unbox_ok");
    KrtIRBasicBlock* end_block = KrtIrBlockCreate(builder, "unbox_end");
    KrtIrBranch(builder,
                KrtIrCompare(builder, KRT_IR_EQ, tag, KrtIrInteger((KrtUInt128)irgen_builtin_tag(target), TOKEN_INT64)),
                ok_block, end_block);

    KrtIrBlockSetCurrent(builder, ok_block);
    KrtIrStore(builder, slot_name, payload);
    KrtIrJump(builder, end_block);

    KrtIrBlockSetCurrent(builder, end_block);
    return KrtIrCast(builder, KrtIrLoad(builder, slot_name), target);
}

static KrtIRValue irgen_expr_cast_expression(KrtIRBuilder* builder, ASTNode* expr) {
    KrtIRValue val = krt_ir_generate_expression(builder, expr->data.cast_expr.expression);
    if (!expr->data.cast_expr.target_is_pointer &&
        expr->data.cast_expr.expression->resolved_type.token == TOKEN_OBJECT) {
        return irgen_unbox_value(builder, val, expr->data.cast_expr.target_type);
    }
    if (expr->data.cast_expr.target_is_pointer) {
        return KrtIrCast(builder, val, expr->declared_type.pointer_depth ? TOKEN_UINT64 : TOKEN_EOF);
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
        index = irgen_checked_array_index(builder, base, index, array_expr, index_expr);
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
    if (operand->is_function_reference && operand->resolved_type.function) {
        KrtFunctionType* signature = operand->resolved_type.function;
        KrtTokenType* types = KrtIrArenaAlloc(builder->arena, (signature->parameter_count + 1) * sizeof(*types));
        for (int i = 0; i < signature->parameter_count; i++) {
            types[i] = KrtSourceStorage(signature->parameters[i]);
        }
        const char** path = krt_ir_get_namespace_path(builder, NULL);
        char* mangled =
            !strcmp(name, "main") ? NULL : name_mangle_function(path, name, types, signature->parameter_count);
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

    case AST_IS_EXPRESSION: {
        KrtIRValue value = krt_ir_generate_expression(builder, expr->data.is_expr.expression);
        KrtIRValue matches = value;
        if (expr->data.is_expr.expression->resolved_type.token == TOKEN_OBJECT) {
            KrtSourceType target = expr->declared_type;
            matches = irgen_type_matches(builder, value, target.type_name,
                                         target.type_name ? (KrtTokenType)0 : target.token);
        }
        if (expr->data.is_expr.binding_name) {
            KrtIrVarTypePush(builder, expr->data.is_expr.binding_name, TOKEN_UINT64, 0);
            KrtIrStore(builder, KrtIrVarTypeResolveIRName(builder, expr->data.is_expr.binding_name), value);
        }
        return KrtIrCompare(builder, KRT_IR_NE, matches, KrtIrInteger(0, TOKEN_UINT64));
    }

    case AST_AS_EXPRESSION:
        return irgen_as_instance(builder, krt_ir_generate_expression(builder, expr->data.as_expr.expression),
                                 expr->data.as_expr.type_name);

    case AST_SIZEOF_EXPRESSION:
        return KrtIrImm(builder, irgen_size_from_token(expr->data.sizeof_expr.type_token));

    case AST_INTERPOLATED_STRING:
        return irgen_expr_interpolated_string(builder, expr);
        break;
    case AST_TUPLE_EXPRESSION:
        return irgen_expr_tuple_expression(builder, expr);
        break;
    case AST_TUPLE_ELEMENT_ACCESS:
        return KrtIrTyped(
            builder,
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
        KrtIRValue old = {0};
        if (op != TOKEN_ASSIGN) {
            old = KrtIrTyped(builder, KrtIrLoadPtrSized(builder, pointer, 0, size), type);
        }
        KrtIRValue value = krt_ir_generate_expression(builder, expr->data.pointer_assignment.value);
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
        return irgen_null_coalesce(builder, krt_ir_generate_expression(builder, expr->data.null_coalescing.left),
                                   krt_ir_generate_expression(builder, expr->data.null_coalescing.right));

    case AST_NULL_CONDITIONAL:
        return irgen_null_conditional(builder, expr);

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
    /* C24: 浮点变量 = 数字字面量 -> 双精度立即数(在通用求值前拦截) */
    if (stmt->data.assignment.name && stmt->data.assignment.value && stmt->data.assignment.value->type == AST_NUMBER) {
        int tok = 0, is_arr = 0;
        if (KrtIrVarTypeFind(builder, stmt->data.assignment.name, &tok, &is_arr) && irgen_is_float_token(tok)) {
            KrtIRValue fval = KrtIrImmF(builder, stmt->data.assignment.value->data.number_value);
            const char* slot0 = KrtIrVarTypeResolveIRName(builder, stmt->data.assignment.name);
            KrtIrStore(builder, slot0, fval);
            return;
        }
    }
    KrtIRValue value = krt_ir_generate_expression(builder, stmt->data.assignment.value);
    const char* target_name = stmt->data.assignment.name;
    const char* current_class = krt_ir_current_class_context(builder);
    int stored = 0;

    if (current_class && target_name) {
        int field_offset = KrtIrLayoutGetOffset(builder, current_class, target_name);
        if (field_offset >= 0) {
            irgen_store_field(builder, KrtIrArg(builder, 0), current_class, target_name, value);
            stored = 1;
        }
    }

    if (!stored && current_class && target_name) {
        char* mangled = krt_ir_mangle_static_member(current_class, target_name);
        if (mangled) {
            KrtIRGlobal* global = KrtIrModuleFindGlobal(builder->module, mangled);
            if (global) {
                KrtIrStore(builder, mangled, value);
                stored = 1;
            }
            KRT_IRGEN_FREE(mangled);
        }
    }

    if (!stored) {
        KrtIrStore(builder, KrtIrVarTypeResolveIRName(builder, target_name), value);
    }
    return;
}
static void irgen_stmt_compound_assignment(KrtIRBuilder* builder, ASTNode* stmt) {
    KrtIRValue current_val =
        KrtIrLoad(builder, KrtIrVarTypeResolveIRName(builder, stmt->data.compound_assignment.name));
    if (irgen_may_mutate(stmt->data.compound_assignment.value)) {
        current_val = irgen_capture(builder, current_val);
    }
    KrtIRValue rhs = krt_ir_generate_expression(builder, stmt->data.compound_assignment.value);
    if (stmt->resolved_type.pointer_depth) {
        KrtSourceType element = stmt->resolved_type;
        element.pointer_depth--;
        rhs = KrtIrMul(builder, KrtIrCast(builder, rhs, TOKEN_UINT64),
                       KrtIrInteger(irgen_size_from_token(KrtSourceStorage(element)), TOKEN_UINT64));
    }
    KrtIRValue result = irgen_compound_value(builder, stmt->data.compound_assignment.operator,
                                             KrtSourceStorage(stmt->resolved_type), current_val, rhs);
    KrtIrStore(builder, KrtIrVarTypeResolveIRName(builder, stmt->data.compound_assignment.name), result);
    return;
}
static void irgen_stmt_array_assignment(KrtIRBuilder* builder, ASTNode* stmt) {
    ASTNode* array_expr = stmt->data.array_assignment.array;
    ASTNode* index_expr = stmt->data.array_assignment.index;
    int element_size = irgen_array_element_size(builder, array_expr);
    KrtIRValue base = KrtIrCast(builder, krt_ir_generate_expression(builder, array_expr), TOKEN_UINT64);
    KrtIRValue index = krt_ir_generate_expression(builder, index_expr);
    index = irgen_checked_array_index(builder, base, index, array_expr, index_expr);
    KrtIRValue value = krt_ir_generate_expression(builder, stmt->data.array_assignment.value);
    KrtTokenType element_type = irgen_array_element_type(builder, stmt->data.array_assignment.array);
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

    KrtIRBasicBlock* blocks[3] = {KrtIrBlockCreate(builder, labels[0]), KrtIrBlockCreate(builder, labels[1]),
                                  KrtIrBlockCreate(builder, labels[2])};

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

    KrtIRBasicBlock* blocks[3] = {KrtIrBlockCreate(builder, labels[0]), KrtIrBlockCreate(builder, labels[1]),
                                  KrtIrBlockCreate(builder, labels[2])};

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

    KrtIRBasicBlock* blocks[3] = {KrtIrBlockCreate(builder, labels[0]), KrtIrBlockCreate(builder, labels[1]),
                                  KrtIrBlockCreate(builder, labels[2])};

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

    KrtIRBasicBlock* blocks[4] = {KrtIrBlockCreate(builder, labels[0]), KrtIrBlockCreate(builder, labels[1]),
                                  KrtIrBlockCreate(builder, labels[2]), KrtIrBlockCreate(builder, labels[3])};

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
    int element_size = irgen_array_element_size(builder, stmt->data.foreach_stmt.iterable);
    KrtIRValue iterable_value = krt_ir_generate_expression(builder, stmt->data.foreach_stmt.iterable);
    KrtIRValue byte_len = KrtIrLoadPtrSized(builder, iterable_value, -KRT_IRGEN_POINTER_SIZE, KRT_IRGEN_POINTER_SIZE);
    KrtIRValue data_len = KrtIrSub(builder, byte_len, KrtIrImm(builder, KRT_IRGEN_HEAP_HEADER_SIZE));
    KrtIRValue array_len =
        (element_size <= 1) ? data_len : KrtIrDiv(builder, data_len, KrtIrImm(builder, element_size));

    char index_var[256];
    snprintf(index_var, sizeof(index_var), "%s__idx", var_name);
    KrtIrAlloc(builder, index_var);
    KrtIrStore(builder, index_var, KRT_IMM_ZERO(builder));

    char loop_labels[4][32];
    for (int i = 0; i < 4; i++) {
        snprintf(loop_labels[i], sizeof(loop_labels[i]), "foreach_%s_%d",
                 i == 0   ? "cond"
                 : i == 1 ? "body"
                 : i == 2 ? "latch"
                          : "end",
                 builder->label_counter++);
    }

    KrtIRBasicBlock* cond_block = KrtIrBlockCreate(builder, loop_labels[0]);
    KrtIRBasicBlock* body_block = KrtIrBlockCreate(builder, loop_labels[1]);
    KrtIRBasicBlock* latch_block = KrtIrBlockCreate(builder, loop_labels[2]);
    KrtIRBasicBlock* end_block = KrtIrBlockCreate(builder, loop_labels[3]);

    KrtIrPushLoopContext(builder, end_block, latch_block);
    KrtIrJump(builder, cond_block);

    KrtIrBlockSetCurrent(builder, cond_block);
    KrtIRValue index_value = KrtIrLoad(builder, index_var);
    KrtIRValue cond = KrtIrCompare(builder, KRT_IR_LT, index_value, array_len);
    KrtIrBranch(builder, cond, body_block, end_block);

    KrtIrBlockSetCurrent(builder, body_block);
    KrtIRValue current_index = KrtIrLoad(builder, index_var);
    KrtIRValue offset =
        (element_size <= 1) ? current_index : KrtIrMul(builder, current_index, KrtIrImm(builder, element_size));
    KrtIRValue element_addr = KrtIrAdd(builder, iterable_value, offset);
    KrtIRValue element_value = KrtIrLoadPtrSized(builder, element_addr, 0, element_size);

    KrtIrAlloc(builder, var_name);
    KrtIrStore(builder, var_name, element_value);

    krt_ir_generate_statement(builder, stmt->data.foreach_stmt.body);

    KrtIrJump(builder, latch_block);

    KrtIrBlockSetCurrent(builder, latch_block);
    KrtIrStore(builder, index_var, KrtIrAdd(builder, KrtIrLoad(builder, index_var), KRT_IMM_ONE(builder)));
    KrtIrJump(builder, cond_block);

    KrtIrBlockSetCurrent(builder, end_block);
}
static void irgen_stmt_switch_statement(KrtIRBuilder* builder, ASTNode* stmt) {
    KrtIRValue cond = krt_ir_generate_expression(builder, stmt->data.switch_stmt.expression);
    char end_label[32];
    int end_label_id = builder->label_counter++;
    snprintf(end_label, sizeof(end_label), "end_%d", end_label_id);
    KrtIRBasicBlock* end_block = KrtIrBlockCreate(builder, end_label);
    KrtIrPushLoopContext(builder, NULL, end_block);

    char** case_labels = (char**)KRT_MALLOC(stmt->data.switch_stmt.case_count * sizeof(char*));
    KrtIRBasicBlock** case_blocks =
        (KrtIRBasicBlock**)KRT_MALLOC(stmt->data.switch_stmt.case_count * sizeof(KrtIRBasicBlock*));
    if (case_labels && case_blocks) {
        for (int i = 0; i < stmt->data.switch_stmt.case_count; i++) {
            case_labels[i] = (char*)KRT_MALLOC(32);
            if (case_labels[i]) {
                int case_label_id = builder->label_counter++;
                snprintf(case_labels[i], 32, "case_%d_%d", case_label_id, i + 1);
                case_blocks[i] = KrtIrBlockCreate(builder, case_labels[i]);
            }
        }
    }

    KrtIRBasicBlock* default_block = NULL;
    char* default_label = NULL;
    if (stmt->data.switch_stmt.default_case) {
        default_label = (char*)KRT_MALLOC(32);
        if (default_label) {
            int default_label_id = builder->label_counter++;
            snprintf(default_label, 32, "default_%d", default_label_id);
            default_block = KrtIrBlockCreate(builder, default_label);
        }
    }

    for (int i = 0; i < stmt->data.switch_stmt.case_count; i++) {
        KrtIRValue case_value =
            krt_ir_generate_expression(builder, stmt->data.switch_stmt.cases[i]->data.case_clause.value);
        KrtIRValue cmp_result = KrtIrCompare(builder, KRT_IR_EQ, cond, case_value);
        KrtIrBranch(builder, cmp_result, case_blocks[i],
                    (i < stmt->data.switch_stmt.case_count - 1) ? case_blocks[i + 1]
                                                                : (default_block ? default_block : end_block));
    }

    if (stmt->data.switch_stmt.default_case) {
        KrtIrJump(builder, default_block);
    } else if (stmt->data.switch_stmt.case_count > 0) {
        KrtIrJump(builder, end_block);
    }

    for (int i = 0; i < stmt->data.switch_stmt.case_count; i++) {
        KrtIrBlockSetCurrent(builder, case_blocks[i]);
        krt_ir_generate_statement(builder, stmt->data.switch_stmt.cases[i]);
        KrtIrJump(builder, end_block);
    }

    if (stmt->data.switch_stmt.default_case) {
        KrtIrBlockSetCurrent(builder, default_block);
        krt_ir_generate_statement(builder, stmt->data.switch_stmt.default_case);
        KrtIrJump(builder, end_block);
    }

    KrtIrBlockSetCurrent(builder, end_block);
    KrtIrNop(builder);
    KrtIrPopLoopContext(builder);

    if (case_labels) {
        for (int i = 0; i < stmt->data.switch_stmt.case_count; i++) {
            KRT_IRGEN_FREE(case_labels[i]);
        }
        KRT_IRGEN_FREE(case_labels);
    }
    KRT_IRGEN_FREE(case_blocks);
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
        pending->cleanup = KrtIrBlockCreate(builder, label);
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
    if (stmt->data.delete_stmt.value &&
        stmt->data.delete_stmt.value->type == AST_STACKALLOC_EXPRESSION) {
        KrtError("delete cannot be applied to a stackalloc buffer; it is not heap allocated");
        return;
    }
    KrtIRValue obj = krt_ir_generate_expression(builder, stmt->data.delete_stmt.value);
    const char* class_name = stmt->data.delete_stmt.resolved_class_name;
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
            if (!exists) {
                KrtIrFunctionCreate(builder, dtor_name, NULL, -1, TOKEN_VOID);
            }

            if (stmt->data.delete_stmt.value) {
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
    irgen_ensure_runtime_function(builder, "__krt_setjmp", 1, TOKEN_INT32);
    irgen_ensure_runtime_function(builder, "__krt_longjmp", 2, TOKEN_VOID);

    /* The parser enters a guard on every speculative parse. Reuse the
     * inactive handler chain, so storage follows nesting depth, not input size. */
    KrtIRFunction* acquire = irgen_ensure_runtime_function(builder, "__krt_acquire_handler", 0, TOKEN_INT64);
    KrtIrBlockSetCurrent(builder, acquire->entry_block);
    /* KrtIrLoad denotes a mutable slot. Take a snapshot before changing the head. */
    KrtIRValue spare = KrtIrCast(builder, KrtIrLoad(builder, "__krt_spare_handler"), TOKEN_INT64);
    KrtIRBasicBlock* reuse = KrtIrBlockCreate(builder, "handler_reuse");
    KrtIRBasicBlock* fresh = KrtIrBlockCreate(builder, "handler_new");
    KrtIrBranch(builder, spare, reuse, fresh);
    KrtIrBlockSetCurrent(builder, reuse);
    KrtIrStore(builder, "__krt_spare_handler", KrtIrLoadPtr(builder, spare, KRT_JMP_BUF_PREV_HANDLER_OFFSET));
    KrtIrReturn(builder, spare);
    KrtIrBlockSetCurrent(builder, fresh);
    KrtIrReturn(builder, irgen_allocate_memory(builder, KrtIrImm(builder, KRT_JMP_BUF_SIZE)));

    /* void __krt_try_enter(void* buf) */
    KrtIRFunction* enter = irgen_ensure_runtime_function(builder, "__krt_try_enter", 1, TOKEN_VOID);
    KrtIrBlockSetCurrent(builder, enter->entry_block);
    KrtIRValue prev = KrtIrLoad(builder, "__krt_handler");
    KrtIRValue prev_slot = KrtIrAdd(builder, KrtIrArg(builder, 0), KrtIrImm(builder, KRT_JMP_BUF_PREV_HANDLER_OFFSET));
    KrtIrStorePtr(builder, prev_slot, 0, prev);
    KrtIrStore(builder, "__krt_handler", KrtIrArg(builder, 0));
    KrtIrReturn(builder, KRT_IMM_ZERO(builder));

    /* void __krt_try_leave(void) */
    KrtIRFunction* leave = irgen_ensure_runtime_function(builder, "__krt_try_leave", 0, TOKEN_VOID);
    KrtIrBlockSetCurrent(builder, leave->entry_block);
    KrtIRValue buf = KrtIrCast(builder, KrtIrLoad(builder, "__krt_handler"), TOKEN_INT64);
    KrtIRValue leave_slot = KrtIrAdd(builder, buf, KrtIrImm(builder, KRT_JMP_BUF_PREV_HANDLER_OFFSET));
    KrtIrStore(builder, "__krt_handler", KrtIrLoadPtr(builder, leave_slot, 0));
    KrtIrStorePtr(builder, leave_slot, 0, KrtIrLoad(builder, "__krt_spare_handler"));
    KrtIrStore(builder, "__krt_spare_handler", buf);
    KrtIrReturn(builder, KRT_IMM_ZERO(builder));

    /* void __krt_throw(void* exception) */
    KrtIRFunction* throw_func = irgen_ensure_runtime_function(builder, "__krt_throw", 1, TOKEN_VOID);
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
    }
    KrtIRValue args[1] = {exception};
    KrtIrCall(builder, "__krt_throw", args, 1);
    return;
}
static void irgen_guard_cleanup(KrtIRBuilder* builder, ASTNode* cleanup, const KrtIRValue* resource) {
    KrtIrCall(builder, "__krt_try_leave", NULL, 0);
    if (resource) {
        irgen_dispose(builder, *resource);
    } else if (cleanup) {
        krt_ir_generate_block(builder, cleanup);
    }
}

static bool irgen_guard_terminated(KrtIRBuilder* builder) {
    KrtIRInst* last = KrtIrBlockGetLastInst(builder->current_block);
    return last && (last->opcode == KRT_IR_RETURN || last->opcode == KRT_IR_JUMP || last->opcode == KRT_IR_BRANCH);
}

static void irgen_guarded_body(KrtIRBuilder* builder, ASTNode* body, ASTNode* clause, ASTNode* cleanup,
                               const KrtIRValue* resource) {
    irgen_ensure_exception_runtime(builder);
    char labels[3][48];
    int id = builder->label_counter++;
    for (int i = 0; i < 3; i++) {
        snprintf(labels[i], sizeof(labels[i]), "guard_%d_%d", id, i);
    }
    KrtIRBasicBlock* normal = KrtIrBlockCreate(builder, labels[0]);
    KrtIRBasicBlock* handler = KrtIrBlockCreate(builder, labels[1]);
    KrtIRBasicBlock* after = KrtIrBlockCreate(builder, labels[2]);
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
    irgen_guard_cleanup(builder, cleanup, resource);
    if (clause) {
        const char* name = clause->data.catch_clause.exception_var;
        if (name) {
            KrtIrVarTypePush(builder, name, (int)TOKEN_INT64, 0);
            KrtIrStore(builder, KrtIrVarTypeResolveIRName(builder, name), exception);
        }
        krt_ir_generate_block(builder, clause->data.catch_clause.catch_block);
        KrtIrVarTypeTruncate(builder, vt_saved);
    } else if (!irgen_guard_terminated(builder)) {
        KrtIrCall(builder, "__krt_throw", &exception, 1);
    }
    if (!irgen_guard_terminated(builder)) {
        KrtIrJump(builder, after);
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
    irgen_guarded_body(builder, stmt->data.using_stmt.body, NULL, NULL, &resource);
}

static void irgen_stmt_try_statement(KrtIRBuilder* builder, ASTNode* stmt) {
    ASTNode* cleanup = stmt->data.try_stmt.finally_clause;
    ASTNode* clause = stmt->data.try_stmt.catch_clause_count ? stmt->data.try_stmt.catch_clauses[0] : NULL;
    if (cleanup && clause) {
        /* The outer finally also protects the catch body. */
        ASTNode inner = *stmt;
        inner.data.try_stmt.finally_clause = NULL;
        irgen_guarded_body(builder, &inner, NULL, cleanup->data.finally_clause.finally_block, NULL);
    } else {
        irgen_guarded_body(builder, stmt->data.try_stmt.try_block, clause,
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
    if ((stmt->data.variable_decl.is_array || stmt->data.variable_decl.array_size) &&
        stmt->data.variable_decl.value && !irgen_array_is_managed(builder, stmt->data.variable_decl.value)) {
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
        KrtIRValue ptr = irgen_allocate_array(builder, stmt->data.variable_decl.array_size, irgen_var_declared_type(stmt));
        KrtIrStore(builder, ir_slot, ptr);
    } else {
        KrtIrAlloc(builder, ir_slot);

        if (stmt->data.variable_decl.value) {
            /* C24: 浮点声明 + 字面量初始化 -> 双精度立即数(保位型) */
            if (irgen_is_float_token((int)irgen_var_declared_type(stmt)) &&
                stmt->data.variable_decl.value->type == AST_NUMBER) {
                KrtIrStore(builder, ir_slot, KrtIrImmF(builder, stmt->data.variable_decl.value->data.number_value));
            } else {
                KrtIRValue init_val = krt_ir_generate_expression(builder, stmt->data.variable_decl.value);
                if (irgen_var_declared_type(stmt) == TOKEN_OBJECT) {
                    KrtSourceType value_type = stmt->data.variable_decl.value->resolved_type;
                    bool value_is_reference = KrtSourceIsPointer(value_type) ||
                                              value_type.token == TOKEN_IDENTIFIER ||
                                              value_type.token == TOKEN_OBJECT ||
                                              value_type.token == TOKEN_STRING ||
                                              value_type.token == TOKEN_TYPE_STRING;
                    KrtTokenType value_token = value_type.token ? value_type.token
                                                                : krt_ir_infer_mangle_type(
                                                                      builder, stmt->data.variable_decl.value);
                    if (!value_is_reference && value_token != 0 && value_token != TOKEN_EOF) {
                        init_val = irgen_box_typed(builder, init_val, value_token);
                    }
                }
                KrtIrStore(builder, ir_slot, init_val);
            }
        } else if (!stmt->data.variable_decl.is_array && KrtSourceIsPointer(stmt->resolved_type) &&
                   stmt->resolved_type.nullable) {
            /* Alloc reserves a slot without clearing it. Initialize on each
             * entry, including locals allocated to reused registers. */
            KrtIrStore(builder, ir_slot, KrtIrImm(builder, 0));
        }
    }
    return;
}
static void irgen_stmt_static_variable_declaration(KrtIRBuilder* builder, ASTNode* stmt) {
    const char* name = stmt->data.static_variable_decl.name;
    const char* current_class = krt_ir_current_class_context(builder);
    char* mangled_name = current_class ? krt_ir_mangle_static_member(current_class, name) : NULL;
    const char* global_name = mangled_name ? mangled_name : name;

    KrtIRGlobal* global = KrtIrModuleFindGlobal(builder->module, global_name);
    bool array = stmt->data.static_variable_decl.is_array;
    if (!global) {
        global = KrtIrModuleAddGlobal(builder, global_name, array ? TOKEN_INT64 : irgen_var_declared_type(stmt));
    }

    if (global && array) {
        /* The slot holds an address. Loads still need the declared element width. */
        KrtIrVarTypePush(builder, global_name, irgen_var_declared_type(stmt), 1);
        if (!irgen_array_is_managed(builder, stmt->data.static_variable_decl.value)) {
            KrtIrVarTypeMarkUnmanaged(builder, global_name);
        }
    } else if (global && stmt->data.static_variable_decl.value) {
        double value = 0.0;
        KrtIRValue integer = {0};
        if (KrtTokenIntegerBits(global->type) &&
            irgen_integer_constant(stmt->data.static_variable_decl.value, &integer)) {
            global->has_initializer = 1;
            global->is_integer_initializer = true;
            global->init_integer = integer.data.integer;
        } else if (krt_ir_evaluate_numeric_constant(stmt->data.static_variable_decl.value, &value)) {
            KrtIrModuleSetGlobalNumberInitializer(global, value);
        }
    }

    KRT_IRGEN_SAFE_FREE(mangled_name);
    return;
}

static void irgen_initialize_static_arrays(KrtIRBuilder* builder) {
    ASTNode* program = builder->initializer_program;
    if (!program) {
        return;
    }
    builder->initializer_program = NULL;
    for (int i = 0; i < program->data.block.statement_count; i++) {
        ASTNode* decl = program->data.block.statements[i];
        if (!decl || decl->type != AST_STATIC_VARIABLE_DECLARATION || !decl->data.static_variable_decl.is_array) {
            continue;
        }
        ASTNode* init = decl->data.static_variable_decl.value;
        ASTNode* size = decl->data.static_variable_decl.array_size;
        KrtTokenType type = irgen_var_declared_type(decl);
        KrtIRValue pointer;
        if (init && init->type == AST_ARRAY_LITERAL) {
            pointer = irgen_typed_array_literal(builder, init, type);
        } else if (init) {
            pointer = krt_ir_generate_expression(builder, init);
        } else if (size) {
            pointer = irgen_allocate_array(builder, size, type);
        } else {
            continue;
        }
        KrtIrStore(builder, decl->data.static_variable_decl.name, pointer);
    }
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

    if (strcmp(stmt->data.function_decl.name, "main") == 0 || strcmp(stmt->data.function_decl.name, "_start") == 0 ||
        strcmp(stmt->data.function_decl.name, "_KrtMainEntry") == 0) {
        mangled_name = NULL;
    } else {
        mangled_name =
            name_mangle_function(ns_path, stmt->data.function_decl.name, stmt->data.function_decl.parameter_types,
                                 stmt->data.function_decl.parameter_count);
    }
    KRT_IRGEN_SAFE_FREE(ns_path);

    const char* func_name = mangled_name ? mangled_name : stmt->data.function_decl.name;
    KrtIRFunction* func = KrtIrFunctionCreate(builder, func_name, params, stmt->data.function_decl.parameter_count,
                                              stmt->data.function_decl.return_type);

    if (strcmp(stmt->data.function_decl.name, "main") == 0) {
        builder->module->main_function = func;
    }

    KrtIRFunction* saved_func = builder->current_function;
    builder->current_function = func;

    int vt_saved = builder->var_type_count;
    for (int pi = 0; pi < stmt->data.function_decl.parameter_count; pi++) {
        KrtIrVarTypePush(
            builder, stmt->data.function_decl.parameters[pi],
            (int)(stmt->data.function_decl.parameter_types ? stmt->data.function_decl.parameter_types[pi] : 0),
            stmt->data.function_decl.parameter_is_array ? stmt->data.function_decl.parameter_is_array[pi] : 0);
    }

    KrtIrFunctionSetEntry(builder, func);
    KRT_IRGEN_SAFE_FREE(params);

    KrtIRBasicBlock* entry = func->entry_block;
    if (!entry || entry->first_inst || entry->next) {
        entry = KrtIrBlockCreate(builder, "entry");
        KrtIrBlockSetCurrent(builder, entry);
    } else {
        builder->current_block = entry;
    }

    if (func == builder->module->main_function) {
        irgen_initialize_static_arrays(builder);
    }
    krt_ir_generate_block(builder, stmt->data.function_decl.body);
    if (!krt_ir_check_has_return(stmt->data.function_decl.body)) {
        KrtIrReturn(builder, KRT_IMM_ZERO(builder));
    }

    builder->current_function = saved_func;
    KrtIrVarTypeTruncate(builder, vt_saved);
    KRT_IRGEN_SAFE_FREE(mangled_name);
    return;
}
static void irgen_stmt_class_declaration(KrtIRBuilder* builder, ASTNode* stmt) {
    if (!stmt->data.class_decl.name) {
        return;
    }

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

                KrtIRFunction* check_func = KrtIrFunctionCreate(builder, check_func_name, NULL, 0, TOKEN_VOID);
                KrtIrFunctionSetEntry(builder, check_func);

                KrtIRBasicBlock* entry = KrtIrBlockCreate(builder, "entry");
                KrtIrBlockSetCurrent(builder, entry);
                KrtIrReturn(builder, KRT_IMM_ZERO(builder));
            }
        }
    }

    krt_ir_push_class_context(builder, stmt->data.class_decl.name);
    KrtIrRegisterClassLayout(builder, stmt->data.class_decl.name, stmt->data.class_decl.body,
                             stmt->data.class_decl.declaration_kind == 1);

    ASTNode* body = stmt->data.class_decl.body;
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
                                params[j + 1].type = member->data.constructor_decl.parameter_types[j];
                            }
                        }
                    }
                    char* mangled = name_mangle_constructor(stmt->data.class_decl.name, pc);
                    KrtIRFunction* func = KrtIrFunctionCreate(builder, mangled, params, pc + 1, TOKEN_VOID);
                    KrtIrFunctionSetEntry(builder, func);
                    KRT_IRGEN_FREE(params);

                    KrtIRBasicBlock* entry_block = func->entry_block;
                    if (!entry_block || entry_block->first_inst || entry_block->next) {
                        entry_block = KrtIrBlockCreate(builder, "entry");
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

                    krt_ir_generate_block(builder, member->data.constructor_decl.body);
                    KrtIrReturn(builder, KRT_IMM_ZERO(builder));
                    KRT_IRGEN_FREE(mangled);
                } else if (member->type == AST_DESTRUCTOR_DECLARATION) {
                    KrtIRParam* params = (KrtIRParam*)KRT_CALLOC(1, sizeof(KrtIRParam));
                    if (params) {
                        params[0].name = "this";
                        params[0].type = TOKEN_UINT64;
                    }
                    char* mangled = krt_ir_mangle_static_member(stmt->data.class_decl.name, "destructor");
                    KrtIRFunction* func = KrtIrFunctionCreate(builder, mangled, params, 1, TOKEN_VOID);
                    KrtIrFunctionSetEntry(builder, func);
                    KRT_IRGEN_FREE(params);

                    KrtIRBasicBlock* entry_block = func->entry_block;
                    if (!entry_block || entry_block->first_inst || entry_block->next) {
                        entry_block = KrtIrBlockCreate(builder, "entry");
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
                        break;
                    }
                    KrtIRFunction* func =
                        KrtIrFunctionCreate(builder, mangled, params, pc + 1, member->data.function_decl.return_type);
                    KrtIrFunctionSetEntry(builder, func);
                    KRT_IRGEN_FREE(params);

                    KrtIRBasicBlock* entry_block = func->entry_block;
                    if (!entry_block || entry_block->first_inst || entry_block->next) {
                        entry_block = KrtIrBlockCreate(builder, "entry");
                        KrtIrBlockSetCurrent(builder, entry_block);
                    } else {
                        builder->current_block = entry_block;
                    }

                    krt_ir_generate_block(builder, member->data.function_decl.body);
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

                                KrtIRFunction* func = KrtIrFunctionCreate(builder, getter_name, params, 1, prop_type);
                                KrtIrFunctionSetEntry(builder, func);

                                KrtIRBasicBlock* entry_block = KrtIrBlockCreate(builder, "entry");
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

                                KrtIRFunction* func = KrtIrFunctionCreate(builder, setter_name, params, 2, TOKEN_VOID);
                                KrtIrFunctionSetEntry(builder, func);

                                KrtIRBasicBlock* entry_block = KrtIrBlockCreate(builder, "entry");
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

                            KrtIRFunction* func = KrtIrFunctionCreate(builder, getter_name, params, 1, prop_type);
                            KrtIrFunctionSetEntry(builder, func);

                            KrtIRBasicBlock* entry_block = KrtIrBlockCreate(builder, "entry");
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

                            KrtIRFunction* func = KrtIrFunctionCreate(builder, setter_name, params, 2, TOKEN_VOID);
                            KrtIrFunctionSetEntry(builder, func);

                            KrtIRBasicBlock* entry_block = KrtIrBlockCreate(builder, "entry");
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

    krt_ir_pop_class_context(builder);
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
        if (mangled_name) {
            function_name = mangled_name;
        }
    } else {
        KrtTokenType* param_types = NULL;
        if (pc > 0) {
            param_types = (KrtTokenType*)KRT_MALLOC(pc * sizeof(KrtTokenType));
            if (param_types) {
                for (int i = 0; i < pc; i++) {
                    param_types[i] = stmt->data.static_function_decl.parameter_types[i];
                }
            }
        }
        mangled_name = name_mangle_function(NULL, function_name, param_types, pc);
        if (param_types) {
            KRT_FREE(param_types);
        }
        if (mangled_name) {
            function_name = mangled_name;
        }
    }

    KrtIRFunction* func =
        KrtIrFunctionCreate(builder, function_name, params, stmt->data.static_function_decl.parameter_count,
                            stmt->data.static_function_decl.return_type);
    int saved_var_type_count = builder->var_type_count;
    for (int i = 0; i < pc; i++) {
        KrtIrVarTypePush(builder, stmt->data.static_function_decl.parameters[i],
                         stmt->data.static_function_decl.parameter_types[i],
                         stmt->data.static_function_decl.parameter_is_array &&
                             stmt->data.static_function_decl.parameter_is_array[i]);
    }
    KrtIrFunctionSetEntry(builder, func);
    KRT_IRGEN_SAFE_FREE(params);

    KrtIRBasicBlock* entry = func->entry_block;
    if (!entry || entry->first_inst || entry->next) {
        entry = KrtIrBlockCreate(builder, "entry");
        KrtIrBlockSetCurrent(builder, entry);
    } else {
        builder->current_block = entry;
    }

    if (strcmp(function_name, "main") == 0) {
        irgen_initialize_static_arrays(builder);
    }
    krt_ir_generate_block(builder, stmt->data.static_function_decl.body);
    if (!krt_ir_check_has_return(stmt->data.static_function_decl.body)) {
        KrtIrReturn(builder, KRT_IMM_ZERO(builder));
    }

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
    case AST_RETURN_STATEMENT:
        irgen_exit_statement(builder, NULL, krt_ir_generate_expression(builder, stmt->data.return_stmt.value));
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
        return irgen_stmt_static_variable_declaration(builder, stmt);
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

/* Lambdas are functions too; creating them up front lets the backend emit a
 * symbol (and therefore an address) for them. */
static bool irgen_lambda_declare_visitor(ASTNode* node, void* context) {
    KrtIRBuilder* builder = (KrtIRBuilder*)context;
    if (!node || node->type != AST_LAMBDA_EXPRESSION) {
        return true;
    }
    char name[64];
    snprintf(name, sizeof(name), "__lambda_%d", builder->label_counter++);
    int count = node->data.lambda_expr.parameter_count;
    /* The closure environment is a trailing hidden parameter: a named
     * function called through a closure simply ignores it. */
    KrtIRParam* params = (KrtIRParam*)KRT_CALLOC((size_t)(count + 1), sizeof(KrtIRParam));
    if (params) {
        for (int i = 0; i < count; i++) {
            params[i].name = node->data.lambda_expr.parameters[i];
            KrtSourceType pt = node->data.lambda_expr.parameter_types
                                   ? node->data.lambda_expr.parameter_types[i]
                                   : (KrtSourceType){.token = TOKEN_INT32};
            params[i].type = KrtSourceAbiStorage(pt);
        }
        params[count].name = "__krt_env";
        params[count].type = TOKEN_UINT64;
    }
    KrtTokenType result = TOKEN_INT32;
    if (node->resolved_type.function && node->resolved_type.function->result.token) {
        result = node->resolved_type.function->result.token;
    }
    KrtIrFunctionCreate(builder, name, params, count + 1, result);
    KRT_FREE(params);
    KRT_FREE(node->ir_name);
    node->ir_name = KRT_STRDUP(name);
    return true;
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
            continue;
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
        char* mangled = (strcmp(name, "main") == 0 || strcmp(name, "_start") == 0 || strcmp(name, "_KrtMainEntry") == 0)
                            ? NULL
                            : name_mangle_function(ns_path, name, stmt->data.function_decl.parameter_types, count);
        KrtIRFunction* function =
            KrtIrFunctionCreate(builder, mangled ? mangled : name, params, count, stmt->data.function_decl.return_type);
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
    irgen_collect_classes(ast);
    KrtAstVisit(ast, irgen_lambda_declare_visitor, builder);

    if (ast->type == AST_BLOCK || ast->type == AST_PROGRAM) {
        for (int i = 0; i < ast->data.block.statement_count; i++) {
            ASTNode* declaration = ast->data.block.statements[i];
            if (declaration && declaration->type == AST_CLASS_DECLARATION) {
                KrtIrRegisterClassLayout(builder, declaration->data.class_decl.name, declaration->data.class_decl.body,
                                         declaration->data.class_decl.declaration_kind == 1);
            }
        }
        irgen_declare_functions(builder, ast);
        int is_program = (ast->type == AST_PROGRAM);
        if (is_program) {
            builder->initializer_program = ast;
        }
        for (int i = 0; is_program && i < ast->data.block.statement_count; i++) {
            ASTNode* stmt = ast->data.block.statements ? ast->data.block.statements[i] : NULL;
            if (!stmt) {
                continue;
            }
            if (stmt->type == AST_STATIC_VARIABLE_DECLARATION) {
                krt_ir_generate_statement(builder, stmt);
            }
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

    if (expr_node->type == AST_STRING ||
        (expr_node->type == AST_BINARY_OPERATION && expr_node->data.binary_op.operator == TOKEN_OP_ADDITION)) {
        return KrtIrDoubleToString(builder, value);
    }

    return value;
}
