static bool semantic_expression_impl(SemanticAnalyzer* analyzer, ASTNode* expr);

static bool source_type_equal(KrtSourceType a, KrtSourceType b) {
    if (a.is_ref != b.is_ref || a.is_array_parameter != b.is_array_parameter || a.is_array != b.is_array) {
        return false;
    }
    if (a.token == TOKEN_IDENTIFIER && b.token == TOKEN_IDENTIFIER && a.type_name && b.type_name &&
        strcmp(a.type_name, b.type_name)) {
        return false;
    }
    if (a.pointer_depth != b.pointer_depth || a.nullable != b.nullable || a.pointee_nullable != b.pointee_nullable ||
        !!a.function != !!b.function) {
        return false;
    }
    if (!a.function) {
        return a.token == b.token;
    }
    if (a.function->parameter_count != b.function->parameter_count ||
        !source_type_equal(a.function->result, b.function->result)) {
        return false;
    }
    for (int i = 0; i < a.function->parameter_count; i++) {
        if (!source_type_equal(a.function->parameters[i], b.function->parameters[i])) {
            return false;
        }
    }
    return true;
}

static bool pointer_error(SemanticAnalyzer* analyzer, ASTNode* node, const char* message) {
    semantic_analyzer_add_error_at(analyzer, node, "%s", message);
    return false;
}

static bool require_memory_permission(SemanticAnalyzer* analyzer, ASTNode* node) {
    return analyzer->unsafe_mem || analyzer->point_depth ||
           pointer_error(analyzer, node, "Pointer operation requires unsafe(using krt.mem;) { ... }");
}

/* Walks the extends/implements chain: does `derived` inherit from `base`? */
static bool semantic_class_derives_from(SemanticAnalyzer* analyzer, const char* derived, const char* base) {
    if (!analyzer || !derived || !base) {
        return false;
    }
    /* object is the root: every class instance can be used through it. */
    if (strcmp(base, "object") == 0) {
        return strcmp(derived, "object") != 0;
    }
    const char* current = derived;
    for (int depth = 0; current && depth < 64; depth++) {
        if (strcmp(current, base) == 0) {
            return true;
        }
        SymbolEntry* symbol = semantic_analyzer_lookup_class(analyzer, current);
        if (!symbol) {
            symbol = symbol_table_lookup(analyzer->symbol_table, current);
        }
        if (!symbol || !symbol->base_class_name) {
            return false;
        }
        current = symbol->base_class_name;
    }
    return false;
}

static bool pointer_assignable(SemanticAnalyzer* analyzer, ASTNode* node, KrtSourceType target, KrtSourceType value) {
    target.is_ref = value.is_ref = false;
    if (!KrtSourceIsPointer(target) && !KrtSourceIsPointer(value)) {
        /* Class instances are references (including in the native SelfHost).
         * Do not treat null-to-class as a mismatched numeric/named value.
         * Raw pointer nullability and unrelated named-type checks stay below. */
        if (value.token == TOKEN_NULL && target.token == TOKEN_IDENTIFIER && target.type_name &&
            semantic_analyzer_lookup_class(analyzer, target.type_name)) {
            return true;
        }
        bool target_string = target.token == TOKEN_STRING || target.token == TOKEN_TYPE_STRING;
        bool value_string = value.token == TOKEN_STRING || value.token == TOKEN_TYPE_STRING;
        bool null_to_string = value.token == TOKEN_NULL && target_string;
        bool null_to_class = value.token == TOKEN_NULL && target.token == TOKEN_IDENTIFIER;
        if (target_string != value_string && !null_to_string) {
            return pointer_error(analyzer, node, "Cannot convert between string and non-string values implicitly");
        }
        bool generic_mismatch = target.type_name && value.type_name &&
                                (strchr(target.type_name, '<') || strchr(value.type_name, '<')) &&
                                strcmp(target.type_name, value.type_name);
        if ((target.token == TOKEN_IDENTIFIER || value.token == TOKEN_IDENTIFIER) && !null_to_class &&
            (target.token != value.token ||
             (target.type_name && value.type_name && strcmp(target.type_name, value.type_name)))) {
            /* Upcast: a derived instance may be used through its base class or
             * an interface it implements. */
            if (target.token == TOKEN_OBJECT) {
                /* Any value is an object: references are used as they are and
                 * scalars are boxed. */
                return true;
            }
            if (target.type_name && value.type_name &&
                semantic_class_derives_from(analyzer, value.type_name, target.type_name)) {
                return true;
            }
            return pointer_error(analyzer, node,
                                 generic_mismatch ? "Incompatible generic instance types" : "Incompatible value types");
        }
        if (target.token == TOKEN_VOID || value.token == TOKEN_VOID) {
            return target.token == value.token || pointer_error(analyzer, node, "Incompatible void value type");
        }
        if (generic_mismatch) {
            return pointer_error(analyzer, node, "Incompatible generic instance types");
        }
        /* Assigning a floating-point value to an integer variable would
         * truncate it silently (C# requires an explicit cast).  Integer
         * widths are deliberately permissive here, matching the language's
         * existing implicit conversions. */
        {
            int tbits = KrtTokenIntegerBits(target.token);
            bool tchar = target.token == TOKEN_CHAR || target.token == TOKEN_BOOL;
            bool vfloat = value.token == TOKEN_FLOAT32 || value.token == TOKEN_FLOAT64;
            if ((tbits || tchar) && vfloat) {
                return pointer_error(analyzer, node,
                                     "Assigning a floating-point value to an integer requires an explicit cast");
            }
        }
        return true;
    }
    if (value.token == TOKEN_NULL && !KrtSourceIsPointer(value)) {
        return target.nullable || pointer_error(analyzer, node, "null requires a nullable pointer type");
    }
    if (value.nullable && !target.nullable) {
        return pointer_error(analyzer, node, "Nullable pointer must be narrowed before use");
    }
    if (value.pointee_nullable != target.pointee_nullable) {
        return pointer_error(analyzer, node, "Incompatible pointee nullability");
    }
    target.nullable = value.nullable = false;
    if (getenv("KRT_DEBUG_FN")) {
        fprintf(stderr, "[fn] target tok=%d pc=%d | value tok=%d pc=%d\n", (int)target.token,
                target.function ? target.function->parameter_count : -1, (int)value.token,
                value.function ? value.function->parameter_count : -1);
        if (target.function && value.function && target.function->parameter_count > 0 &&
            value.function->parameter_count > 0 && target.function->parameters && value.function->parameters) {
            fprintf(stderr, "[fn]  tgt ret=%d val ret=%d; tgt p0=%d val p0=%d\n", (int)target.function->result.token,
                    (int)value.function->result.token, (int)target.function->parameters[0].token,
                    (int)value.function->parameters[0].token);
        }
    }
    if (source_type_equal(target, value)) {
        return true;
    }
    if (!target.function && !value.function && target.token == TOKEN_VOID && target.pointer_depth == 1 &&
        value.pointer_depth) {
        return true;
    }
    return pointer_error(analyzer, node, "Incompatible pointer or function pointer types; use an explicit cast");
}

/* Existing arrays share their storage. Only a literal can convert its elements
 * while allocating a new array with the destination stride. */
static bool semantic_check_storage_value(SemanticAnalyzer* analyzer, ASTNode* value, KrtSourceType target, bool array) {
    if (KrtSourceIsPointer(target) || target.token == TOKEN_AUTO) {
        return true;
    }
    if (!array) {
        bool numeric = KrtTokenIntegerBits(target.token) || target.token == TOKEN_FLOAT32 ||
                       target.token == TOKEN_FLOAT64 || target.token == TOKEN_BOOL || target.token == TOKEN_CHAR;
        return !numeric || !semantic_is_array_value(analyzer, value) ||
               pointer_error(analyzer, value, "Cannot assign an array to a scalar");
    }
    if (value->type == AST_TERNARY_OPERATION) {
        return semantic_check_storage_value(analyzer, value->data.ternary_op.true_value, target, true) &&
               semantic_check_storage_value(analyzer, value->data.ternary_op.false_value, target, true);
    }
    if (value->type == AST_ARRAY_LITERAL && !KrtSourceIsPointer(value->resolved_type)) {
        target.is_array_parameter = false;
        for (int i = 0; i < value->data.array_literal.element_count; i++) {
            ASTNode* element = value->data.array_literal.elements[i];
            /* Integer array elements follow store-time narrowing rules. */
            if (!semantic_check_storage_value(analyzer, element, target, false) ||
                !pointer_assignable(analyzer, element, target, element->resolved_type)) {
                return false;
            }
        }
        value->resolved_type = target;
        return true;
    }
    KrtTokenType source = semantic_array_element_type(analyzer, value);
    if (source != TOKEN_EOF) {
        return source == target.token ||
               pointer_error(analyzer, value, "Array element type must match the declared type");
    }
    if (value->type == AST_NULL || KrtSourceIsPointer(value->resolved_type)) {
        return true;
    }
    return pointer_error(analyzer, value, "Array assignment requires an array value");
}

static bool semantic_check_rebinding(SemanticAnalyzer* analyzer, SymbolEntry* symbol, ASTNode* value) {
    symbol->tuple_arity = 0;
    if (symbol->is_array) {
        /* A reassignment may be conditional. Only runtime length is reliable afterwards. */
        symbol->const_array_size = -1;
    }
    return semantic_check_storage_value(analyzer, value, symbol->source_type, symbol->is_array) &&
           pointer_assignable(analyzer, value, symbol->source_type, value->resolved_type);
}

static bool semantic_check_assignment_value(SemanticAnalyzer* analyzer, ASTNode* left, ASTNode* right) {
    if (left->type == AST_IDENTIFIER) {
        SymbolEntry* symbol = symbol_table_lookup_scope_chain(analyzer->symbol_table, left->data.identifier_name);
        if (symbol) {
            return semantic_check_rebinding(analyzer, symbol, right);
        }
    }
    bool array = semantic_array_element_type(analyzer, left) != TOKEN_EOF;
    return semantic_check_storage_value(analyzer, right, left->resolved_type, array) &&
           pointer_assignable(analyzer, right, left->resolved_type, right->resolved_type);
}

static bool call_argument_assignable(SemanticAnalyzer* analyzer, ASTNode* arg, KrtSourceType parameter) {
    if (!parameter.is_ref) {
        if (arg->is_ref_argument) {
            return pointer_error(analyzer, arg, "ref argument supplied to a value parameter");
        }
        if (!semantic_check_storage_value(analyzer, arg, parameter, parameter.is_array_parameter)) {
            return false;
        }
        return pointer_assignable(analyzer, arg, parameter, arg->resolved_type);
    }
    parameter.is_ref = false;
    if ((arg->type != AST_IDENTIFIER && arg->type != AST_ARRAY_ACCESS && arg->type != AST_POINTER_DEREFERENCE &&
         arg->type != AST_MEMBER_ACCESS) ||
        arg->is_function_reference) {
        return pointer_error(analyzer, arg, "ref argument requires a writable variable or memory lvalue");
    }
    if (arg->type == AST_IDENTIFIER) {
        SymbolEntry* symbol = symbol_table_lookup_scope_chain(analyzer->symbol_table, arg->data.identifier_name);
        if (!symbol || symbol->is_array) {
            return pointer_error(analyzer, arg, "ref requires a scalar slot; pass an array element instead");
        }
    } else if (arg->type == AST_MEMBER_ACCESS && arg->data.member_access.resolved_is_array) {
        return pointer_error(analyzer, arg, "ref requires a scalar slot; pass an array element instead");
    }
    if (!semantic_check_write_target(analyzer, arg)) {
        return false;
    }
    if (!source_type_equal(parameter, arg->resolved_type)) {
        return pointer_error(analyzer, arg, "ref argument type must match exactly, including pointer nullability");
    }
    arg->is_ref_argument = true;
    return true;
}

static bool pointer_pointee(SemanticAnalyzer* analyzer, ASTNode* node, KrtSourceType pointer, KrtSourceType* element) {
    if (!require_memory_permission(analyzer, node)) {
        return false;
    }
    if (pointer.nullable) {
        return pointer_error(analyzer, node, "Nullable pointer must be narrowed before dereference or arithmetic");
    }
    if (!pointer.pointer_depth) {
        return pointer_error(analyzer, node, "Expected a data pointer");
    }
    *element = pointer;
    element->pointer_depth--;
    element->nullable = pointer.pointee_nullable & 1;
    element->pointee_nullable >>= 1;
    if (!element->pointer_depth && !element->function && element->token == TOKEN_VOID) {
        return pointer_error(analyzer, node, "void* has no element size; cast to a typed pointer first");
    }
    return true;
}

static bool pointer_update_assignable(SemanticAnalyzer* analyzer, ASTNode* node, KrtSourceType target,
                                      KrtSourceType value, KrtTokenType op) {
    if (op == TOKEN_ASSIGN) {
        return pointer_assignable(analyzer, node, target, value);
    }
    if (KrtSourceIsPointer(target)) {
        KrtSourceType element;
        if ((op != TOKEN_PLUS_ASSIGN && op != TOKEN_MINUS_ASSIGN) || KrtSourceIsPointer(value) ||
            !KrtTokenIntegerBits(value.token)) {
            return pointer_error(analyzer, node, "Pointer compound assignment requires += or -= integer");
        }
        return pointer_pointee(analyzer, node, target, &element);
    }
    if ((target.token == TOKEN_FLOAT32 || target.token == TOKEN_FLOAT64) && op == TOKEN_MOD_ASSIGN) {
        return pointer_error(analyzer, node, "Floating remainder assignment is not supported");
    }
    if (KrtTokenIsBitwiseAssignment(op) &&
        (!KrtTokenIntegerBits(target.token) || !KrtTokenIntegerBits(value.token) || KrtSourceIsPointer(value))) {
        return pointer_error(analyzer, node, "Bitwise compound assignment requires integer operands");
    }
    return pointer_assignable(analyzer, node, target, value);
}

static bool analyze_pointer_index(SemanticAnalyzer* analyzer, ASTNode* node, ASTNode* array, ASTNode* index,
                                  ASTNode* value) {
    KrtSourceType element;
    if (!pointer_pointee(analyzer, node, array->resolved_type, &element)) {
        return false;
    }
    if (!KrtTokenIntegerBits(KrtSourceStorage(index->resolved_type)) || KrtSourceIsPointer(index->resolved_type)) {
        return pointer_error(analyzer, node, "Pointer index must be an integer");
    }
    node->resolved_type = element;
    return !value || pointer_assignable(analyzer, node, element, value->resolved_type);
}

bool semantic_analyzer_analyze_expression(SemanticAnalyzer* analyzer, ASTNode* expr) {
    if (!analyzer || !expr) {
        return false;
    }
    switch (expr->type) {
    case AST_ADDRESS_OF: {
        ASTNode* operand = expr->data.address_of.operand;
        if (!require_memory_permission(analyzer, expr) || !semantic_analyzer_analyze_expression(analyzer, operand)) {
            return false;
        }
        if (operand->type != AST_IDENTIFIER && operand->type != AST_POINTER_DEREFERENCE &&
            operand->type != AST_ARRAY_ACCESS && operand->type != AST_MEMBER_ACCESS) {
            return pointer_error(analyzer, expr, "Address operand must be a variable, element, field, or function");
        }
        expr->resolved_type = operand->resolved_type;
        bool function_symbol = false;
        if (operand->type == AST_IDENTIFIER) {
            SymbolEntry* symbol =
                symbol_table_lookup_scope_chain(analyzer->symbol_table, operand->data.identifier_name);
            function_symbol = symbol && symbol->type == SYMBOL_FUNCTION;
        }
        if (!function_symbol) {
            if (!semantic_check_write_target(analyzer, operand)) {
                return false;
            }
            if (expr->resolved_type.pointer_depth >= 64) {
                return pointer_error(analyzer, expr, "Pointer nesting exceeds 64 levels");
            }
            expr->resolved_type.pointee_nullable =
                (expr->resolved_type.pointee_nullable << 1) | expr->resolved_type.nullable;
            expr->resolved_type.nullable = false;
            expr->resolved_type.pointer_depth++;
        }
        return true;
    }
    case AST_POINTER_DEREFERENCE:
        return semantic_analyzer_analyze_expression(analyzer, expr->data.pointer_deref.pointer) &&
               pointer_pointee(analyzer, expr, expr->data.pointer_deref.pointer->resolved_type, &expr->resolved_type);
    case AST_POINTER_ASSIGNMENT: {
        ASTNode* pointer = expr->data.pointer_assignment.pointer;
        ASTNode* value = expr->data.pointer_assignment.value;
        return semantic_analyzer_analyze_expression(analyzer, pointer) &&
               semantic_analyzer_analyze_expression(analyzer, value) &&
               pointer_pointee(analyzer, expr, pointer->resolved_type, &expr->resolved_type) &&
               pointer_update_assignable(analyzer, expr, expr->resolved_type, value->resolved_type,
                                         expr->data.pointer_assignment.operator);
    }
    case AST_STACKALLOC_EXPRESSION: {
        ASTNode* count = expr->data.stackalloc_expr.count_expr;
        if (!require_memory_permission(analyzer, expr) || !semantic_analyzer_analyze_expression(analyzer, count)) {
            return false;
        }
        if (!KrtTokenIntegerBits(KrtSourceStorage(count->resolved_type)) || KrtSourceIsPointer(count->resolved_type)) {
            return pointer_error(analyzer, expr, "stackalloc count must be an integer");
        }
        if ((count->type == AST_UNARY_OPERATION && count->data.unary_op.operator== TOKEN_MINUS &&
                                                   count->data.unary_op.operand->type == AST_NUMBER &&
                                                   count->data.unary_op.operand->data.number_value> 0) ||
            (!KrtSourceIsPointer(expr->declared_type) && !KrtTokenIntegerBits(expr->declared_type.token) &&
             expr->declared_type.token != TOKEN_FLOAT32 && expr->declared_type.token != TOKEN_FLOAT64 &&
             expr->declared_type.token != TOKEN_BOOL && expr->declared_type.token != TOKEN_CHAR)) {
            return pointer_error(analyzer, expr, "stackalloc requires a sized type and a nonnegative count");
        }
        expr->resolved_type = expr->declared_type;
        if (expr->resolved_type.pointer_depth >= 64) {
            return pointer_error(analyzer, expr, "Pointer nesting exceeds 64 levels");
        }
        expr->resolved_type.pointee_nullable =
            (expr->resolved_type.pointee_nullable << 1) | expr->resolved_type.nullable;
        expr->resolved_type.nullable = false;
        expr->resolved_type.pointer_depth++;
        return true;
    }
    case AST_IS_EXPRESSION: {
        ASTNode* value = expr->data.is_expr.expression;
        if (!semantic_analyzer_analyze_expression(analyzer, value)) {
            return false;
        }
        KrtSourceType source = value->resolved_type, target = expr->declared_type;
        source.nullable = false;
        bool reference = source.token == TOKEN_OBJECT || source.token == TOKEN_NULL ||
                         (source.token == TOKEN_IDENTIFIER && source.type_name &&
                          semantic_analyzer_lookup_class(analyzer, source.type_name));
        if (reference && !KrtSourceIsPointer(source)) {
            if (KrtSourceIsPointer(target)) {
                return pointer_error(analyzer, expr, "Object pattern cannot bind a pointer");
            }
            if (target.type_name && !semantic_analyzer_lookup_class(analyzer, target.type_name)) {
                return pointer_error(analyzer, expr, "Unknown type in 'is'");
            }
            expr->resolved_type = (KrtSourceType){.token = TOKEN_BOOL};
            return true;
        }
        if (!KrtSourceIsPointer(target) || target.nullable || !source_type_equal(source, target)) {
            return pointer_error(analyzer, expr, "Pointer pattern must name the same non-nullable pointer type");
        }
        expr->resolved_type = (KrtSourceType){.token = TOKEN_BOOL};
        return true;
    }
    case AST_CALL: {
        SymbolEntry* symbol = !expr->data.call.object
                                  ? symbol_table_lookup_scope_chain(analyzer->symbol_table, expr->data.call.name)
                                  : NULL;
        KrtSourceType callee = symbol ? symbol->source_type : (KrtSourceType){0};
        if (expr->data.call.object && expr->data.call.name && !strcmp(expr->data.call.name, "__expr_call__")) {
            if (!semantic_analyzer_analyze_expression(analyzer, expr->data.call.object)) {
                return false;
            }
            callee = expr->data.call.object->resolved_type;
        }
        bool class_method = symbol && symbol->type == SYMBOL_FUNCTION && !expr->data.call.object &&
                            semantic_analyzer_get_current_class_context(analyzer);
        if (callee.function && !callee.pointer_depth && !class_method) {
            expr->is_indirect_call = !symbol || symbol->type != SYMBOL_FUNCTION;
            /* A delegate variable is a function value, not raw memory, so it
             * does not need the memory permission; raw function pointers do. */
            bool delegate_variable = symbol && symbol->type == SYMBOL_VARIABLE && callee.function;
            if (expr->is_indirect_call && callee.nullable) {
                return pointer_error(analyzer, expr,
                                     "Function pointer call requires a non-null pointer in unsafe code");
            }
            if (expr->is_indirect_call && !delegate_variable && !require_memory_permission(analyzer, expr)) {
                return pointer_error(analyzer, expr,
                                     "Function pointer call requires a non-null pointer in unsafe code");
            }
            KrtFunctionType* fn = callee.function;
            if (expr->data.call.argument_count != fn->parameter_count) {
                return pointer_error(analyzer, expr, "Function pointer signature argument count mismatch");
            }
            if (fn->parameter_count > 0 && !fn->parameters) {
                return pointer_error(analyzer, expr, "Function pointer signature has no parameter types");
            }
            for (int i = 0; i < fn->parameter_count; i++) {
                ASTNode* arg = expr->data.call.arguments[i];
                if (!semantic_analyzer_analyze_expression(analyzer, arg) ||
                    !call_argument_assignable(analyzer, arg, fn->parameters[i])) {
                    return false;
                }
            }
            expr->function_type = fn;
            expr->resolved_type = fn->result;
            return true;
        }
        if (callee.pointer_depth) {
            return pointer_error(analyzer, expr, "A data pointer is not a callable fn value");
        }
        break;
    }
    default:
        break;
    }
    if (!semantic_expression_impl(analyzer, expr)) {
        return false;
    }
    if ((expr->type != AST_MEMBER_ACCESS && expr->type != AST_NULL_CONDITIONAL && expr->type != AST_NULL_COALESCING &&
         expr->type != AST_AS_EXPRESSION && expr->type != AST_LAMBDA_EXPRESSION) ||
        !expr->resolved_type.token) {
        KrtTokenType inferred = semantic_analyzer_infer_expression_type(analyzer, expr);
        if (inferred != TOKEN_UNKNOWN) {
            bool is_array = expr->resolved_type.is_array;
            expr->resolved_type = (KrtSourceType){.token = inferred, .is_array = is_array};
        }
    }
    switch (expr->type) {
    case AST_THIS: {
        const char* owner = semantic_analyzer_get_current_class_context(analyzer);
        if (owner) {
            expr->resolved_type = (KrtSourceType){.token = TOKEN_IDENTIFIER, .type_name = (char*)owner};
        }
        break;
    }
    case AST_BOOLEAN:
        expr->resolved_type = (KrtSourceType){.token = TOKEN_BOOL};
        break;
    case AST_STRING:
        expr->resolved_type = (KrtSourceType){.token = TOKEN_STRING};
        break;
    case AST_CHAR_LITERAL:
        expr->resolved_type = (KrtSourceType){.token = TOKEN_CHAR};
        break;
    case AST_ASSIGNMENT:
        expr->resolved_type =
            expr->data.assignment.value ? expr->data.assignment.value->resolved_type : (KrtSourceType){0};
        break;
    case AST_COMPOUND_ASSIGNMENT:
        expr->resolved_type = expr->data.compound_assignment.value ? expr->data.compound_assignment.value->resolved_type
                                                                   : (KrtSourceType){0};
        break;
    case AST_UNSAFE_CALL:
        if (expr->data.unsafe_call.expression) {
            expr->resolved_type = expr->data.unsafe_call.expression->resolved_type;
        }
        break;
    case AST_NEW_EXPRESSION:
        expr->resolved_type = (KrtSourceType){.token = TOKEN_IDENTIFIER, .type_name = expr->data.new_expr.class_name};
        break;
    case AST_NEW_ARRAY_EXPRESSION:
        expr->resolved_type = (KrtSourceType){.token = expr->data.new_array_expr.type_token,
                                              .type_name = expr->data.new_array_expr.element_type};
        break;
    case AST_NUMBER:
        if (expr->declared_type.token) {
            expr->resolved_type = expr->declared_type;
        }
        break;
    case AST_NULL:
        expr->resolved_type.token = TOKEN_NULL;
        break;
    case AST_ARRAY_LITERAL: {
        KrtSourceType element = {0};
        bool nullable = false;
        for (int i = 0; i < expr->data.array_literal.element_count; i++) {
            KrtSourceType type = expr->data.array_literal.elements[i]->resolved_type;
            nullable |= type.nullable || type.token == TOKEN_NULL;
            if (KrtSourceIsPointer(type) && !element.token) {
                element = type;
            }
        }
        if (element.token) {
            element.nullable |= nullable;
            for (int i = 0; i < expr->data.array_literal.element_count; i++) {
                if (!pointer_assignable(analyzer, expr, element, expr->data.array_literal.elements[i]->resolved_type)) {
                    return false;
                }
            }
            if (element.pointer_depth >= 64) {
                return pointer_error(analyzer, expr, "Pointer nesting exceeds 64 levels");
            }
            expr->resolved_type = element;
            expr->resolved_type.pointer_depth++;
            expr->resolved_type.pointee_nullable = (element.pointee_nullable << 1) | element.nullable;
            expr->resolved_type.nullable = false;
        } else if (expr->data.array_literal.element_count > 0) {
            /* Infer the common type here so conditional expressions and
             * inferred declarations see the same array element width. */
            element = expr->data.array_literal.elements[0]->resolved_type;
            for (int i = 1; i < expr->data.array_literal.element_count; ++i) {
                KrtTokenType next = expr->data.array_literal.elements[i]->resolved_type.token;
                element.token = semantic_ternary_result_type(element.token, next);
            }
            expr->resolved_type = element;
        }
        break;
    }
    case AST_CALL: {
        const char* owner = expr->data.call.resolved_class_name;
        const char* key = expr->data.call.resolved_mangled_name;
        SymbolEntry* cls = owner ? semantic_analyzer_lookup_class(analyzer, owner) : NULL;
        SymbolEntry* method =
            cls && cls->nested_table && key ? symbol_table_lookup_scope_chain(cls->nested_table, key) : NULL;
        if (!method && key) {
            method = symbol_table_lookup_scope_chain(analyzer->symbol_table, key);
        }
        if (!method && !key && !expr->data.call.object) {
            SymbolEntry* function = NULL;
            for (SymbolTable* table = analyzer->symbol_table; table && !function; table = table->parent_table) {
                function = symbol_table_lookup_scope_chain(table, expr->data.call.name);
            }
            if (!function) {
                function = symbol_table_lookup_scope_chain(analyzer->global_symbol_table, expr->data.call.name);
            }
            if (function && function->type == SYMBOL_FUNCTION) {
                /* A class body may call a global function after trying its own
                 * overloads; say so instead of resolving silently. */
                semantic_analyzer_add_warning(analyzer, "Call to '%s' resolved to a global function",
                                              expr->data.call.name);
                method = function;
            }
        }
        if (method && method->source_type.function) {
            KrtFunctionType* fn = method->source_type.function;
            if (fn->parameter_count != expr->data.call.argument_count) {
                return pointer_error(analyzer, expr, "Function signature argument count mismatch");
            }
            for (int i = 0; i < fn->parameter_count; i++) {
                if (!call_argument_assignable(analyzer, expr->data.call.arguments[i], fn->parameters[i])) {
                    return false;
                }
            }
            expr->function_type = fn;
            expr->resolved_type = fn->result;
        }
        break;
    }
    case AST_IDENTIFIER: {
        SymbolEntry* symbol = symbol_table_lookup_scope_chain(analyzer->symbol_table, expr->data.identifier_name);
        if (symbol && symbol->source_type.token) {
            expr->resolved_type = symbol->source_type;
        }
        expr->is_ref_binding = expr->resolved_type.is_ref;
        expr->resolved_type.is_ref = false;
        expr->is_function_reference = symbol && symbol->type == SYMBOL_FUNCTION;
        break;
    }
    case AST_CAST_EXPRESSION: {
        KrtSourceType value = expr->data.cast_expr.expression->resolved_type;
        if (expr->declared_type.token) {
            expr->resolved_type = expr->declared_type;
        }
        if (KrtSourceIsPointer(expr->resolved_type) || KrtSourceIsPointer(value)) {
            if (!require_memory_permission(analyzer, expr)) {
                return false;
            }
            KrtSourceType scalar = KrtSourceIsPointer(value) ? expr->resolved_type : value;
            if (!KrtSourceIsPointer(scalar) && scalar.token != TOKEN_NULL && !KrtTokenIntegerBits(scalar.token)) {
                return pointer_error(analyzer, expr, "Pointer casts require pointers or integers");
            }
            if ((value.nullable || value.token == TOKEN_NULL) && !expr->resolved_type.nullable) {
                return pointer_error(analyzer, expr, "A cast cannot remove pointer nullability; use a pattern");
            }
            if (value.pointee_nullable & ~expr->resolved_type.pointee_nullable) {
                return pointer_error(analyzer, expr, "A cast cannot remove pointee nullability");
            }
        }
        break;
    }
    case AST_ARRAY_ACCESS:
        if (expr->data.array_access.array->type == AST_IDENTIFIER) {
            SymbolEntry* array = symbol_table_lookup_scope_chain(analyzer->symbol_table,
                                                                 expr->data.array_access.array->data.identifier_name);
            if (array && array->is_array) {
                expr->resolved_type = array->source_type;
                expr->resolved_type.token = array->value_type;
                expr->resolved_type.is_array = false;
            }
        }
        if (expr->data.array_access.array->type == AST_MEMBER_ACCESS &&
            expr->data.array_access.array->data.member_access.resolved_is_array) {
            expr->resolved_type = expr->data.array_access.array->resolved_type;
            expr->resolved_type.is_array = false;
        }
        if (expr->data.array_access.array->type == AST_NEW_ARRAY_EXPRESSION) {
            expr->resolved_type = expr->data.array_access.array->resolved_type;
            expr->resolved_type.is_array = false;
        }
        if (expr->data.array_access.array->resolved_type.token == TOKEN_TYPE_STRING &&
            semantic_array_element_type(analyzer, expr->data.array_access.array) == TOKEN_EOF &&
            !(expr->data.array_access.array->type == AST_MEMBER_ACCESS &&
              expr->data.array_access.array->data.member_access.resolved_is_array)) {
            expr->resolved_type = (KrtSourceType){.token = TOKEN_CHAR};
        }
        if (KrtSourceIsPointer(expr->data.array_access.array->resolved_type)) {
            return analyze_pointer_index(analyzer, expr, expr->data.array_access.array, expr->data.array_access.index,
                                         NULL);
        }
        break;
    case AST_UNARY_OPERATION: {
        KrtTokenType op = expr->data.unary_op.operator;
        ASTNode* target = expr->data.unary_op.operand;
        KrtTokenType type = target->resolved_type.token;
        if ((op == TOKEN_MINUS || op == TOKEN_PLUS || op == TOKEN_TILDE) && semantic_is_array_value(analyzer, target)) {
            return pointer_error(analyzer, expr, "Unary operator requires a scalar or array element");
        }
        if (op == TOKEN_TILDE && (type == TOKEN_FLOAT32 || type == TOKEN_FLOAT64)) {
            return pointer_error(analyzer, expr, "Bitwise complement requires an integer operand");
        }
        if (op == TOKEN_INCREMENT || op == TOKEN_DECREMENT) {
            if (target->type != AST_IDENTIFIER && target->type != AST_ARRAY_ACCESS &&
                target->type != AST_POINTER_DEREFERENCE && target->type != AST_MEMBER_ACCESS) {
                return pointer_error(analyzer, expr, "Increment/decrement requires a variable or memory lvalue");
            }
            if (target->is_function_reference) {
                return pointer_error(analyzer, expr, "A function symbol is not a writable lvalue");
            }
            if (!semantic_check_write_target(analyzer, target)) {
                return false;
            }
            if (semantic_array_element_type(analyzer, target) != TOKEN_EOF ||
                (!KrtSourceIsPointer(target->resolved_type) && !KrtTokenIntegerBits(type) && type != TOKEN_FLOAT32 &&
                 type != TOKEN_FLOAT64 && type != TOKEN_CHAR)) {
                return pointer_error(analyzer, expr, "Increment/decrement requires a numeric or pointer lvalue");
            }
        }
        if (KrtSourceIsPointer(target->resolved_type)) {
            expr->resolved_type = target->resolved_type;
            KrtSourceType element;
            if (op != TOKEN_INCREMENT && op != TOKEN_DECREMENT) {
                return pointer_error(analyzer, expr, "Invalid unary pointer operator");
            }
            return pointer_pointee(analyzer, expr, expr->resolved_type, &element);
        }
        break;
    }
    case AST_BINARY_OPERATION: {
        KrtSourceType a = expr->data.binary_op.left->resolved_type, b = expr->data.binary_op.right->resolved_type;
        bool ap = KrtSourceIsPointer(a), bp = KrtSourceIsPointer(b);
        KrtTokenType op = expr->data.binary_op.operator;
        if (!ap && !bp) {
            if ((op == TOKEN_BITWISE_AND || op == TOKEN_BITWISE_OR || op == TOKEN_PIPE || op == TOKEN_BITWISE_XOR ||
                 op == TOKEN_LSHIFT || op == TOKEN_RSHIFT) &&
                (a.token == TOKEN_FLOAT32 || a.token == TOKEN_FLOAT64 || b.token == TOKEN_FLOAT32 ||
                 b.token == TOKEN_FLOAT64 || semantic_is_array_value(analyzer, expr->data.binary_op.left) ||
                 semantic_is_array_value(analyzer, expr->data.binary_op.right))) {
                return pointer_error(analyzer, expr, "Bitwise operations require integer operands");
            }
            /* Comparing class references produces bool, not the left named
             * type. Preserve that result before assignment compatibility. */
            bool class_operand =
                (a.token == TOKEN_IDENTIFIER && a.type_name && semantic_analyzer_lookup_class(analyzer, a.type_name)) ||
                (b.token == TOKEN_IDENTIFIER && b.type_name && semantic_analyzer_lookup_class(analyzer, b.type_name));
            if (class_operand &&
                (op == TOKEN_EQUAL || op == TOKEN_NOT_EQUAL || op == TOKEN_LESS || op == TOKEN_GREATER ||
                 op == TOKEN_LESS_EQUAL || op == TOKEN_GREATER_EQUAL || op == TOKEN_AND || op == TOKEN_OR)) {
                expr->resolved_type = (KrtSourceType){.token = TOKEN_BOOL};
            }
            break;
        }
        if (!require_memory_permission(analyzer, expr)) {
            return false;
        }
        bool equality = op == TOKEN_EQUAL || op == TOKEN_NOT_EQUAL;
        if (equality && (a.token == TOKEN_NULL || b.token == TOKEN_NULL)) {
            expr->resolved_type.token = TOKEN_BOOL;
            break;
        }
        if (equality && ap && bp) {
            a.nullable = b.nullable = false;
            if (!source_type_equal(a, b)) {
                return pointer_error(analyzer, expr, "Pointer operands must have matching types");
            }
            expr->resolved_type.token = TOKEN_BOOL;
            break;
        }
        if (a.nullable || b.nullable) {
            return pointer_error(analyzer, expr, "Nullable pointer must be narrowed before arithmetic or comparison");
        }
        if (ap && bp) {
            if (!source_type_equal(a, b)) {
                return pointer_error(analyzer, expr, "Pointer operands must have matching types");
            }
            if (op == TOKEN_MINUS) {
                KrtSourceType element;
                if (!pointer_pointee(analyzer, expr, a, &element)) {
                    return false;
                }
                expr->resolved_type.token = TOKEN_UINT64;
            } else if (equality || op == TOKEN_LESS || op == TOKEN_GREATER || op == TOKEN_LESS_EQUAL ||
                       op == TOKEN_GREATER_EQUAL) {
                if (a.function && !a.pointer_depth && !equality) {
                    return pointer_error(analyzer, expr, "Function pointers only support equality comparisons");
                }
                expr->resolved_type.token = TOKEN_BOOL;
            } else {
                return pointer_error(analyzer, expr, "Invalid pointer operator");
            }
        } else {
            KrtSourceType element, pointer = ap ? a : b, integer = ap ? b : a;
            if ((op != TOKEN_PLUS && !(op == TOKEN_MINUS && ap)) || !KrtTokenIntegerBits(integer.token)) {
                return pointer_error(analyzer, expr, "Pointer arithmetic requires pointer +/- integer");
            }
            if (!pointer_pointee(analyzer, expr, pointer, &element)) {
                return false;
            }
            expr->resolved_type = pointer;
        }
        break;
    }
    case AST_TERNARY_OPERATION: {
        KrtSourceType a = expr->data.ternary_op.true_value->resolved_type;
        KrtSourceType b = expr->data.ternary_op.false_value->resolved_type;
        if (KrtSourceIsPointer(a) || KrtSourceIsPointer(b)) {
            if (a.token == TOKEN_NULL) {
                a = b;
                a.nullable = true;
            }
            if (b.token == TOKEN_NULL) {
                b = a;
                b.nullable = true;
            }
            a.nullable |= b.nullable;
            if (!pointer_assignable(analyzer, expr, a, b)) {
                return false;
            }
            expr->resolved_type = a;
        }
        break;
    }
    default:
        break;
    }
    return true;
}
