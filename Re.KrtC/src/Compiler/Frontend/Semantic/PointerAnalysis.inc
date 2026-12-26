static bool semantic_expression_impl(SemanticAnalyzer* analyzer, ASTNode* expr);
static SymbolEntry* semantic_lookup_value(SemanticAnalyzer* analyzer, ASTNode* expr, const char* name);
static bool semantic_analyze_member_access(SemanticAnalyzer* analyzer, ASTNode* expr);
static bool semantic_require_bool_condition(SemanticAnalyzer* analyzer, ASTNode* node, ASTNode* cond);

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

static SymbolEntry* semantic_lookup_qualified_class(SemanticAnalyzer* analyzer, const char* name) {
    if (!analyzer || !name) {
        return NULL;
    }
    SymbolEntry* direct = semantic_analyzer_lookup_class(analyzer, name);
    if (direct || !strchr(name, '.')) {
        return direct;
    }
    char buffer[512];
    if (strlen(name) >= sizeof(buffer)) {
        return NULL;
    }
    strcpy(buffer, name);
    char* dot = strchr(buffer, '.');
    *dot = '\0';
    SymbolEntry* current = symbol_table_lookup_scope_chain(analyzer->symbol_table, buffer);
    if (!current && analyzer->global_symbol_table) {
        current = symbol_table_lookup(analyzer->global_symbol_table, buffer);
    }
    char* rest = dot + 1;
    while (current && current->nested_table) {
        char* next = strchr(rest, '.');
        if (next) {
            *next = '\0';
        }
        SymbolEntry* child = symbol_table_lookup(current->nested_table, rest);
        if (!child) {
            return NULL;
        }
        if (!next) {
            return child->type == SYMBOL_CLASS ? child : NULL;
        }
        current = child;
        rest = next + 1;
    }
    return NULL;
}

static char* semantic_qualified_name(SemanticAnalyzer* analyzer, ASTNode* node) {
    if (!analyzer || !node) {
        return NULL;
    }
    if (node->type == AST_IDENTIFIER) {
        return node->data.identifier_name;
    }
    if (node->type != AST_MEMBER_ACCESS) {
        return NULL;
    }
    char* prefix = semantic_qualified_name(analyzer, node->data.member_access.object);
    const char* member = node->data.member_access.member_name;
    if (!prefix || !member) {
        return NULL;
    }
    size_t length = strlen(prefix) + strlen(member) + 2;
    char* full = KrtArenaAlloc(analyzer->type_arena, length);
    if (!full) {
        return NULL;
    }
    snprintf(full, length, "%s.%s", prefix, member);
    return full;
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
        SymbolEntry* symbol = semantic_lookup_qualified_class(analyzer, current);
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

static void semantic_record_const_int(SemanticAnalyzer* analyzer, SymbolEntry* symbol, long value) {
    if (!analyzer || !symbol) {
        return;
    }
    for (int i = 0; i < analyzer->const_count; i++) {
        if (analyzer->const_symbols[i] == symbol) {
            analyzer->const_values[i] = value;
            return;
        }
    }
    if (analyzer->const_count == analyzer->const_capacity) {
        if (!krt_capacity_can_grow(analyzer->const_capacity, sizeof(*analyzer->const_symbols))) {
            return;
        }
        int capacity = analyzer->const_capacity ? analyzer->const_capacity * 2 : 16;
        SymbolEntry** symbols = KRT_REALLOC(analyzer->const_symbols, (size_t)capacity * sizeof(*symbols));
        if (!symbols) {
            return;
        }
        analyzer->const_symbols = symbols;
        long* values = KRT_REALLOC(analyzer->const_values, (size_t)capacity * sizeof(*values));
        if (!values) {
            return;
        }
        analyzer->const_values = values;
        analyzer->const_capacity = capacity;
    }
    analyzer->const_symbols[analyzer->const_count] = symbol;
    analyzer->const_values[analyzer->const_count] = value;
    analyzer->const_count++;
}

static bool semantic_lookup_const_int(SemanticAnalyzer* analyzer, SymbolEntry* symbol, long* result) {
    if (!analyzer || !symbol || !symbol->is_const) {
        return false;
    }
    for (int i = 0; i < analyzer->const_count; i++) {
        if (analyzer->const_symbols[i] == symbol) {
            *result = analyzer->const_values[i];
            return true;
        }
    }
    return false;
}

static bool semantic_try_constant_int(SemanticAnalyzer* analyzer, ASTNode* expr, long* result) {
    if (!expr || !result) {
        return false;
    }
    if (expr->type == AST_NUMBER) {
        if (!expr->is_integer_literal) {
            return false;
        }
        if (expr->integer_value > (KrtUInt128)LONG_MAX) {
            if (expr->declared_type.token == TOKEN_INT32) {
                *result = (long)(int32_t)(uint32_t)expr->integer_value;
                return true;
            }
            return false;
        }
        *result = (long)expr->integer_value;
        return true;
    }
    if (expr->type == AST_CHAR_LITERAL) {
        *result = (long)(unsigned char)expr->data.char_value;
        return true;
    }
    if (expr->type == AST_BOOLEAN) {
        *result = expr->data.boolean_value ? 1 : 0;
        return true;
    }
    if (expr->type == AST_IDENTIFIER) {
        SymbolEntry* symbol = symbol_table_lookup_scope_chain(analyzer->symbol_table, expr->data.identifier_name);
        return semantic_lookup_const_int(analyzer, symbol, result);
    }
    if (expr->type == AST_UNARY_OPERATION) {
        KrtTokenType op = expr->data.unary_op.operator;
        ASTNode* operand = expr->data.unary_op.operand;
        if (op == TOKEN_MINUS && operand && operand->type == AST_NUMBER && operand->is_integer_literal &&
            operand->integer_value == (KrtUInt128)LONG_MAX + 1) {
            *result = LONG_MIN;
            return true;
        }
        long value;
        if (!semantic_try_constant_int(analyzer, operand, &value)) {
            return false;
        }
        if (op == TOKEN_PLUS) {
            *result = value;
            return true;
        }
        if (op == TOKEN_MINUS) {
            return !__builtin_sub_overflow(0L, value, result);
        }
        if (op == TOKEN_TILDE) {
            *result = ~value;
            return true;
        }
        return false;
    }
    if (expr->type == AST_BINARY_OPERATION) {
        long a, b;
        if (!semantic_try_constant_int(analyzer, expr->data.binary_op.left, &a) ||
            !semantic_try_constant_int(analyzer, expr->data.binary_op.right, &b)) {
            return false;
        }
        switch (expr->data.binary_op.operator) {
        case TOKEN_PLUS:
            return !__builtin_add_overflow(a, b, result);
        case TOKEN_MINUS:
            return !__builtin_sub_overflow(a, b, result);
        case TOKEN_MULTIPLY:
            return !__builtin_mul_overflow(a, b, result);
        case TOKEN_DIVIDE:
            if (b == 0 || (a == LONG_MIN && b == -1)) {
                return false;
            }
            *result = a / b;
            return true;
        case TOKEN_MODULO:
            if (b == 0 || (a == LONG_MIN && b == -1)) {
                return false;
            }
            *result = a % b;
            return true;
        case TOKEN_LSHIFT:
            if (b < 0 || b >= 63) {
                return false;
            }
            *result = (long)((unsigned long)a << b);
            return true;
        case TOKEN_RSHIFT:
            if (b < 0 || b >= 64) {
                return false;
            }
            *result = a >> b;
            return true;
        case TOKEN_BITWISE_AND:
            *result = a & b;
            return true;
        case TOKEN_BITWISE_OR:
            *result = a | b;
            return true;
        case TOKEN_BITWISE_XOR:
            *result = a ^ b;
            return true;
        default:
            return false;
        }
    }
    return false;
}

static bool semantic_constant_int_out_of_range(ASTNode* expr) {
    if (!expr) {
        return false;
    }
    if (expr->type == AST_NUMBER) {
        return expr->is_integer_literal && expr->declared_type.token != TOKEN_INT32 &&
               expr->integer_value > (KrtUInt128)LONG_MAX;
    }
    if (expr->type == AST_UNARY_OPERATION) {
        KrtTokenType op = expr->data.unary_op.operator;
        ASTNode* operand = expr->data.unary_op.operand;
        if ((op == TOKEN_MINUS || op == TOKEN_PLUS) && operand && operand->type == AST_NUMBER &&
            operand->is_integer_literal) {
            KrtUInt128 limit = (KrtUInt128)LONG_MAX + (op == TOKEN_MINUS ? 1 : 0);
            return operand->integer_value > limit;
        }
        return (op == TOKEN_MINUS || op == TOKEN_PLUS || op == TOKEN_TILDE) &&
               semantic_constant_int_out_of_range(operand);
    }
    if (expr->type == AST_BINARY_OPERATION) {
        return semantic_constant_int_out_of_range(expr->data.binary_op.left) ||
               semantic_constant_int_out_of_range(expr->data.binary_op.right);
    }
    return false;
}

static bool semantic_expression_is_array_container(SemanticAnalyzer* analyzer, ASTNode* expr) {
    if (!expr) {
        return false;
    }
    if (expr->type == AST_IDENTIFIER) {
        SymbolEntry* symbol = symbol_table_lookup_scope_chain(analyzer->symbol_table, expr->data.identifier_name);
        return symbol && symbol->is_array;
    }
    if (expr->type == AST_MEMBER_ACCESS) {
        return expr->data.member_access.resolved_is_array || expr->resolved_type.is_array;
    }
    if (expr->type == AST_NEW_ARRAY_EXPRESSION || expr->type == AST_ARRAY_LITERAL || KrtAstIsArrayView(expr)) {
        return true;
    }
    if (expr->type == AST_TERNARY_OPERATION) {
        return semantic_expression_is_array_container(analyzer, expr->data.ternary_op.true_value) ||
               semantic_expression_is_array_container(analyzer, expr->data.ternary_op.false_value);
    }
    return expr->resolved_type.is_array;
}

static bool semantic_array_element_source_type(SemanticAnalyzer* analyzer, ASTNode* expr, KrtSourceType* out) {
    if (!expr || !out) {
        return false;
    }
    if (expr->type == AST_IDENTIFIER) {
        SymbolEntry* symbol = symbol_table_lookup_scope_chain(analyzer->symbol_table, expr->data.identifier_name);
        if (symbol && symbol->is_array) {
            *out = symbol->source_type;
            if (!out->token) {
                out->token = symbol->value_type;
            }
            out->is_array = false;
            out->is_array_parameter = false;
            out->is_ref = false;
            return true;
        }
        return false;
    }
    if (expr->type == AST_MEMBER_ACCESS && expr->data.member_access.resolved_is_array) {
        *out = expr->resolved_type;
        out->is_array = false;
        out->is_array_parameter = false;
        out->is_ref = false;
        return true;
    }
    if (expr->type == AST_NEW_ARRAY_EXPRESSION) {
        *out = (KrtSourceType){.token = expr->data.new_array_expr.type_token,
                               .type_name = expr->data.new_array_expr.type_token == TOKEN_IDENTIFIER
                                                ? expr->data.new_array_expr.element_type
                                                : NULL};
        return true;
    }
    if (expr->type == AST_ARRAY_LITERAL) {
        if (expr->data.array_literal.element_count > 0 && expr->data.array_literal.elements[0] &&
            KrtSourceIsPointer(expr->data.array_literal.elements[0]->resolved_type)) {
            *out = expr->data.array_literal.elements[0]->resolved_type;
            return true;
        }
        if (expr->resolved_type.token) {
            *out = expr->resolved_type;
            out->is_array = false;
            out->is_array_parameter = false;
            out->is_ref = false;
            return true;
        }
        if (expr->data.array_literal.element_count > 0 && expr->data.array_literal.elements[0]) {
            *out = expr->data.array_literal.elements[0]->resolved_type;
            return true;
        }
        return false;
    }
    if (KrtAstIsArrayView(expr)) {
        *out = (KrtSourceType){.token = expr->data.cast_expr.target_type};
        if (out->token == TOKEN_IDENTIFIER && expr->declared_type.type_name) {
            out->type_name = expr->declared_type.type_name;
        }
        return true;
    }
    if (expr->type == AST_TERNARY_OPERATION) {
        if (expr->data.ternary_op.true_value->type == AST_NULL) {
            return semantic_array_element_source_type(analyzer, expr->data.ternary_op.false_value, out);
        }
        if (expr->data.ternary_op.false_value->type == AST_NULL) {
            return semantic_array_element_source_type(analyzer, expr->data.ternary_op.true_value, out);
        }
        KrtSourceType a, b;
        if (semantic_array_element_source_type(analyzer, expr->data.ternary_op.true_value, &a) &&
            semantic_array_element_source_type(analyzer, expr->data.ternary_op.false_value, &b)) {
            *out = a;
            return true;
        }
        return false;
    }
    if (expr->type == AST_NULL_COALESCING) {
        ASTNode* left = expr->data.null_coalescing.left;
        ASTNode* right = expr->data.null_coalescing.right;
        KrtSourceType element;
        bool found = false;
        if (left && left->type != AST_NULL && semantic_array_element_source_type(analyzer, left, &element)) {
            found = true;
        } else if (right && right->type != AST_NULL && semantic_array_element_source_type(analyzer, right, &element)) {
            found = true;
        }
        if (!found) {
            return false;
        }
        *out = element;
        if (!KrtSourceIsPointer(*out)) {
            out->nullable = expr->resolved_type.nullable;
        }
        return true;
    }
    if (expr->resolved_type.is_array) {
        *out = expr->resolved_type;
        out->is_array = false;
        out->is_array_parameter = false;
        out->is_ref = false;
        return true;
    }
    return false;
}

static bool semantic_types_compatible(SemanticAnalyzer* analyzer, KrtSourceType a, KrtSourceType b) {
    if (!a.token || !b.token || a.token == TOKEN_UNKNOWN || b.token == TOKEN_UNKNOWN || a.token == TOKEN_EOF ||
        b.token == TOKEN_EOF) {
        return true;
    }
    if (a.token == TOKEN_NULL || b.token == TOKEN_NULL) {
        KrtSourceType other = a.token == TOKEN_NULL ? b : a;
        if (other.token == TOKEN_NULL || KrtSourceIsPointer(other) || other.token == TOKEN_STRING ||
            other.token == TOKEN_TYPE_STRING || other.token == TOKEN_OBJECT || other.is_array) {
            return true;
        }
        return other.token == TOKEN_IDENTIFIER && other.type_name &&
               semantic_analyzer_lookup_class(analyzer, other.type_name);
    }
    bool a_string = a.token == TOKEN_STRING || a.token == TOKEN_TYPE_STRING;
    bool b_string = b.token == TOKEN_STRING || b.token == TOKEN_TYPE_STRING;
    if (a_string || b_string) {
        return a_string && b_string;
    }
    if (a.token == TOKEN_VOID || b.token == TOKEN_VOID) {
        return a.token == b.token;
    }
    if (a.token == TOKEN_BOOL || b.token == TOKEN_BOOL) {
        return a.token == b.token;
    }
    if (KrtSourceIsPointer(a) || KrtSourceIsPointer(b)) {
        if (!KrtSourceIsPointer(a) || !KrtSourceIsPointer(b)) {
            return false;
        }
        KrtSourceType x = a, y = b;
        x.nullable = y.nullable = false;
        x.is_ref = y.is_ref = false;
        return source_type_equal(x, y);
    }
    if (a.token == TOKEN_OBJECT || b.token == TOKEN_OBJECT) {
        return true;
    }
    if (a.token == TOKEN_IDENTIFIER || b.token == TOKEN_IDENTIFIER) {
        if (a.token != b.token) {
            return false;
        }
        if (!a.type_name || !b.type_name || !strcmp(a.type_name, b.type_name)) {
            return true;
        }
        return semantic_class_derives_from(analyzer, a.type_name, b.type_name) ||
               semantic_class_derives_from(analyzer, b.type_name, a.type_name);
    }
    bool a_num =
        KrtTokenIntegerBits(a.token) || a.token == TOKEN_CHAR || a.token == TOKEN_FLOAT32 || a.token == TOKEN_FLOAT64;
    bool b_num =
        KrtTokenIntegerBits(b.token) || b.token == TOKEN_CHAR || b.token == TOKEN_FLOAT32 || b.token == TOKEN_FLOAT64;
    return a_num && b_num;
}

static bool pointer_assignable(SemanticAnalyzer* analyzer, ASTNode* node, KrtSourceType target, KrtSourceType value) {
    target.is_ref = value.is_ref = false;
    if (target.is_array && !KrtSourceIsPointer(target) && KrtSourceIsPointer(value) && !value.function &&
        value.pointer_depth == 1) {
        if (value.nullable && !target.nullable) {
            return pointer_error(analyzer, node, "Nullable pointer must be narrowed before use");
        }
        KrtSourceType element = value;
        element.pointer_depth = 0;
        element.nullable = false;
        element.pointee_nullable = 0;
        element.is_array = false;
        element.is_array_parameter = false;
        element.is_ref = false;
        KrtSourceType array_target = target;
        array_target.is_array = false;
        array_target.is_array_parameter = false;
        array_target.is_ref = false;
        array_target.nullable = false;
        if (source_type_equal(array_target, element)) {
            return true;
        }
        return pointer_error(analyzer, node, "Array element type must match the declared type");
    }
    if (!KrtSourceIsPointer(target) && !KrtSourceIsPointer(value)) {
        /* Class instances are references (including in the native SelfHost).
         * Do not treat null-to-class as a mismatched numeric/named value.
         * Raw pointer nullability and unrelated named-type checks stay below. */
        if (value.token == TOKEN_NULL && target.token == TOKEN_IDENTIFIER && target.type_name &&
            semantic_analyzer_lookup_class(analyzer, target.type_name)) {
            return true;
        }
        if (target.token == TOKEN_OBJECT && value.token != TOKEN_VOID) {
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
    if (target.token == TOKEN_AUTO) {
        return true;
    }
    if (!array) {
        if (KrtSourceIsPointer(target)) {
            return true;
        }
        bool numeric = KrtTokenIntegerBits(target.token) || target.token == TOKEN_FLOAT32 ||
                       target.token == TOKEN_FLOAT64 || target.token == TOKEN_BOOL || target.token == TOKEN_CHAR;
        return !numeric || !semantic_is_array_value(analyzer, value) ||
               pointer_error(analyzer, value, "Cannot assign an array to a scalar");
    }
    if (value->type == AST_TERNARY_OPERATION) {
        return semantic_check_storage_value(analyzer, value->data.ternary_op.true_value, target, true) &&
               semantic_check_storage_value(analyzer, value->data.ternary_op.false_value, target, true);
    }
    if (value->type == AST_NULL_COALESCING) {
        ASTNode* right = value->data.null_coalescing.right;
        if (right && right->type != AST_NULL && !semantic_check_storage_value(analyzer, right, target, true)) {
            return false;
        }
    }
    if (value->type == AST_ARRAY_LITERAL) {
        target.is_array_parameter = false;
        target.is_array = false;
        target.is_ref = false;
        for (int i = 0; i < value->data.array_literal.element_count; i++) {
            ASTNode* element = value->data.array_literal.elements[i];
            if (!semantic_check_storage_value(analyzer, element, target, false) ||
                !pointer_assignable(analyzer, element, target, element->resolved_type)) {
                return false;
            }
        }
        value->resolved_type = target;
        return true;
    }
    KrtSourceType source;
    if (semantic_array_element_source_type(analyzer, value, &source)) {
        /* For scalar elements, nullable describes the array container rather
         * than the element; compare elements without it and enforce narrowing
         * on the container separately. */
        bool target_nullable_container = target.nullable && !KrtSourceIsPointer(target);
        bool source_nullable_container = source.nullable && !KrtSourceIsPointer(source);
        target.is_array_parameter = false;
        target.is_array = false;
        target.is_ref = false;
        source.is_array_parameter = false;
        source.is_array = false;
        source.is_ref = false;
        if (!KrtSourceIsPointer(target)) {
            target.nullable = false;
        }
        if (!KrtSourceIsPointer(source)) {
            source.nullable = false;
        }
        if (source_nullable_container && !target_nullable_container) {
            return pointer_error(analyzer, value, "Nullable pointer must be narrowed before use");
        }
        if (source_type_equal(target, source)) {
            return true;
        }
        return pointer_error(analyzer, value, "Array element type must match the declared type");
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

static bool pointer_bitwise_operand(KrtSourceType type) {
    return KrtTokenIntegerBits(type.token) > 0 || type.token == TOKEN_CHAR;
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
        (!pointer_bitwise_operand(target) || !pointer_bitwise_operand(value) || KrtSourceIsPointer(value))) {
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

static bool semantic_analyze_array_access_post(SemanticAnalyzer* analyzer, ASTNode* expr) {
    ASTNode* array = expr->data.array_access.array;
    if (!array) {
        return true;
    }
    bool array_operand = false;
    if (array->type == AST_IDENTIFIER) {
        SymbolEntry* symbol = symbol_table_lookup_scope_chain(analyzer->symbol_table, array->data.identifier_name);
        if (symbol && symbol->is_array) {
            expr->resolved_type = symbol->source_type;
            if (!expr->resolved_type.token) {
                expr->resolved_type.token = symbol->value_type;
            }
            expr->resolved_type.is_array = false;
            expr->resolved_type.is_array_parameter = false;
            expr->resolved_type.is_ref = false;
            array_operand = true;
        } else if (symbol &&
                   (symbol->source_type.token == TOKEN_STRING || symbol->source_type.token == TOKEN_TYPE_STRING ||
                    symbol->value_type == TOKEN_STRING || symbol->value_type == TOKEN_TYPE_STRING)) {
            expr->resolved_type = (KrtSourceType){.token = TOKEN_CHAR};
            array_operand = true;
        }
    } else if (array->type == AST_MEMBER_ACCESS && array->data.member_access.resolved_is_array) {
        expr->resolved_type = array->resolved_type;
        expr->resolved_type.is_array = false;
        expr->resolved_type.is_array_parameter = false;
        expr->resolved_type.is_ref = false;
        array_operand = true;
    } else if (array->type == AST_NEW_ARRAY_EXPRESSION) {
        expr->resolved_type = array->resolved_type;
        expr->resolved_type.is_array = false;
        array_operand = true;
    } else if (array->type == AST_ARRAY_LITERAL || KrtAstIsArrayView(array)) {
        KrtSourceType element;
        if (semantic_array_element_source_type(analyzer, array, &element)) {
            expr->resolved_type = element;
            array_operand = true;
        }
    } else if (array->resolved_type.token == TOKEN_STRING || array->resolved_type.token == TOKEN_TYPE_STRING) {
        if (array->type == AST_STRING) {
            /* IrGen keys string element size off the string type token. */
            array->resolved_type.token = TOKEN_TYPE_STRING;
        }
        expr->resolved_type = (KrtSourceType){.token = TOKEN_CHAR};
        array_operand = true;
    }
    if (array_operand) {
        return true;
    }
    if (KrtSourceIsPointer(array->resolved_type)) {
        return analyze_pointer_index(analyzer, expr, array, expr->data.array_access.index, NULL);
    }
    return true;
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
        if ((count->type == AST_UNARY_OPERATION && (count->data.unary_op.operator) == TOKEN_MINUS &&
             count->data.unary_op.operand->type == AST_NUMBER && count->data.unary_op.operand->data.number_value > 0) ||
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
         expr->type != AST_AS_EXPRESSION && expr->type != AST_LAMBDA_EXPRESSION &&
         expr->type != AST_TERNARY_OPERATION && expr->type != AST_TUPLE_ELEMENT_ACCESS) ||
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
    case AST_BASE: {
        /* 'base' is the same object viewed as the direct base class: member
         * lookup starts at the base, which is what makes base.M() non-virtual
         * even when the derived class overrides M. */
        const char* owner = semantic_analyzer_get_current_class_context(analyzer);
        if (owner) {
            SymbolEntry* cls = semantic_analyzer_lookup_class(analyzer, owner);
            const char* base = (cls && cls->base_class_name) ? cls->base_class_name : owner;
            expr->resolved_type = (KrtSourceType){.token = TOKEN_IDENTIFIER, .type_name = (char*)base};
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
        return semantic_analyze_array_access_post(analyzer, expr);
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

static bool semantic_check_array_index(SemanticAnalyzer* analyzer, ASTNode* container, ASTNode* index_expr) {
    if (!index_expr) {
        semantic_analyzer_add_error_at(analyzer, container, "Array access is missing its index");
        return false;
    }
    KrtTokenType index_type = semantic_analyzer_infer_expression_type(analyzer, index_expr);
    if (KrtSourceIsPointer(index_expr->resolved_type) || semantic_is_array_value(analyzer, index_expr) ||
        (index_type != TOKEN_EOF && index_type != TOKEN_UNKNOWN && KrtTokenIntegerBits(index_type) == 0)) {
        semantic_analyzer_add_error_at(analyzer, index_expr, "Array index must be an integer");
        return false;
    }
    if (semantic_constant_int_out_of_range(index_expr)) {
        semantic_analyzer_add_error_at(analyzer, index_expr, "Array index is out of range");
        return false;
    }
    return true;
}

static bool semantic_check_array_length(SemanticAnalyzer* analyzer, ASTNode* length) {
    if (!length || !semantic_analyzer_analyze_expression(analyzer, length)) {
        return false;
    }
    KrtTokenType type = semantic_analyzer_infer_expression_type(analyzer, length);
    if (KrtSourceIsPointer(length->resolved_type) || semantic_is_array_value(analyzer, length) ||
        (type != TOKEN_EOF && type != TOKEN_UNKNOWN && !KrtTokenIntegerBits(type))) {
        semantic_analyzer_add_error_at(analyzer, length, "Array size must be an integer");
        return false;
    }
    if (semantic_constant_int_out_of_range(length)) {
        semantic_analyzer_add_error_at(analyzer, length, "Array size is out of range");
        return false;
    }
    long size;
    if (semantic_try_constant_int(analyzer, length, &size) && size < 0) {
        semantic_analyzer_add_error_at(analyzer, length, "Array size cannot be negative");
        return false;
    }
    return true;
}

static long semantic_member_array_size(SemanticAnalyzer* analyzer, ASTNode* member) {
    const char* cls = member->data.member_access.resolved_class_name;
    const char* name = member->data.member_access.member_name;
    const char* mangled = member->data.member_access.resolved_mangled_name;
    SymbolEntry* owner = cls ? semantic_analyzer_lookup_class(analyzer, cls) : NULL;
    SymbolEntry* field = NULL;
    if (owner && owner->nested_table) {
        field = mangled ? semantic_lookup_exact_in_class(owner->nested_table, mangled) : NULL;
        if (!field) {
            field = semantic_lookup_exact_in_class(owner->nested_table, name);
        }
    }
    return field ? field->const_array_size : -1;
}

static bool semantic_validate_array_access(SemanticAnalyzer* analyzer, ASTNode* node, ASTNode* array, ASTNode* index,
                                           const char* non_array_message) {
    if (!array) {
        return true;
    }
    bool is_array = false;
    bool is_pointer = false;
    bool is_string = false;
    long size = -1;
    if (array->type == AST_IDENTIFIER) {
        SymbolEntry* symbol = symbol_table_lookup_scope_chain(analyzer->symbol_table, array->data.identifier_name);
        if (!symbol) {
            return true;
        }
        if (symbol->is_array) {
            is_array = true;
            size = symbol->const_array_size;
        } else if (KrtSourceIsPointer(symbol->source_type)) {
            is_pointer = true;
        } else if (symbol->source_type.token == TOKEN_STRING || symbol->source_type.token == TOKEN_TYPE_STRING ||
                   symbol->value_type == TOKEN_STRING || symbol->value_type == TOKEN_TYPE_STRING ||
                   array->resolved_type.token == TOKEN_STRING || array->resolved_type.token == TOKEN_TYPE_STRING) {
            is_string = true;
        } else {
            semantic_analyzer_add_error_at(analyzer, node, "%s", non_array_message);
            return false;
        }
    } else if (array->type == AST_MEMBER_ACCESS) {
        if (array->data.member_access.resolved_is_array || array->resolved_type.is_array) {
            is_array = true;
            size = semantic_member_array_size(analyzer, array);
        } else if (KrtSourceIsPointer(array->resolved_type)) {
            is_pointer = true;
        } else if (array->resolved_type.token == TOKEN_STRING || array->resolved_type.token == TOKEN_TYPE_STRING) {
            is_string = true;
        } else {
            semantic_analyzer_add_error_at(analyzer, node, "%s", non_array_message);
            return false;
        }
    } else if (array->type == AST_NEW_ARRAY_EXPRESSION) {
        is_array = true;
        long n;
        if (semantic_try_constant_int(analyzer, array->data.new_array_expr.size, &n) && n >= 0) {
            size = n;
        }
    } else if (array->type == AST_ARRAY_LITERAL) {
        is_array = true;
        size = array->data.array_literal.element_count;
    } else if (KrtAstIsArrayView(array)) {
        is_array = true;
    } else if (array->type == AST_STRING) {
        is_string = true;
    } else if (KrtSourceIsPointer(array->resolved_type)) {
        is_pointer = true;
    } else if (array->resolved_type.token == TOKEN_STRING || array->resolved_type.token == TOKEN_TYPE_STRING) {
        is_string = true;
    } else {
        KrtSourceType element;
        if (semantic_array_element_source_type(analyzer, array, &element)) {
            is_array = true;
        } else {
            semantic_analyzer_add_error_at(analyzer, node, "%s", non_array_message);
            return false;
        }
    }
    (void)is_pointer;
    (void)is_string;
    if (is_array && index) {
        long idx;
        if (semantic_try_constant_int(analyzer, index, &idx)) {
            if (idx < 0) {
                if (size >= 0) {
                    semantic_analyzer_add_error_at(analyzer, index, "Array index %ld is out of bounds (size %ld)", idx,
                                                   size);
                } else {
                    semantic_analyzer_add_error_at(analyzer, index, "Array index cannot be negative");
                }
                return false;
            }
            if (size >= 0 && idx >= size) {
                semantic_analyzer_add_error_at(analyzer, index, "Array index %ld is out of bounds (size %ld)", idx,
                                               size);
                return false;
            }
        }
    }
    return true;
}

static bool semantic_statement_breaks_loop(const ASTNode* stmt) {
    if (!stmt) {
        return false;
    }
    switch (stmt->type) {
    case AST_BREAK_STATEMENT:
        return true;
    case AST_BLOCK:
        for (int i = 0; i < stmt->data.block.statement_count; i++) {
            if (semantic_statement_breaks_loop(stmt->data.block.statements[i])) {
                return true;
            }
        }
        return false;
    case AST_IF_STATEMENT:
        return semantic_statement_breaks_loop(stmt->data.if_stmt.then_branch) ||
               semantic_statement_breaks_loop(stmt->data.if_stmt.else_branch);
    case AST_UNSAFE_CALL:
        return semantic_statement_breaks_loop(stmt->data.unsafe_call.expression);
    case AST_POINT_BLOCK:
        return semantic_statement_breaks_loop(stmt->data.point_block.body);
    case AST_FIXED_STATEMENT:
        return semantic_statement_breaks_loop(stmt->data.fixed_statement.body);
    case AST_TRY_STATEMENT:
        for (int i = 0; i < stmt->data.try_stmt.catch_clause_count; i++) {
            ASTNode* clause = stmt->data.try_stmt.catch_clauses ? stmt->data.try_stmt.catch_clauses[i] : NULL;
            if (clause && semantic_statement_breaks_loop(clause->data.catch_clause.catch_block)) {
                return true;
            }
        }
        return semantic_statement_breaks_loop(stmt->data.try_stmt.try_block) ||
               (stmt->data.try_stmt.finally_clause &&
                semantic_statement_breaks_loop(stmt->data.try_stmt.finally_clause->data.finally_clause.finally_block));
    default:
        return false;
    }
}

static bool semantic_statement_guarantees_return(ASTNode* stmt) {
    if (!stmt) {
        return false;
    }
    if (stmt->type == AST_RETURN_STATEMENT || stmt->type == AST_THROW_STATEMENT) {
        return true;
    }
    if (stmt->type == AST_WHILE_STATEMENT) {
        ASTNode* condition = stmt->data.while_stmt.condition;
        return condition && condition->type == AST_BOOLEAN && condition->data.boolean_value &&
               !semantic_statement_breaks_loop(stmt->data.while_stmt.body);
    }
    if (stmt->type == AST_DO_WHILE_STATEMENT) {
        if (semantic_statement_guarantees_return(stmt->data.do_while_stmt.body)) {
            return true;
        }
        ASTNode* condition = stmt->data.do_while_stmt.condition;
        return condition && condition->type == AST_BOOLEAN && condition->data.boolean_value &&
               !semantic_statement_breaks_loop(stmt->data.do_while_stmt.body);
    }
    if (stmt->type == AST_FOR_STATEMENT) {
        ASTNode* condition = stmt->data.for_stmt.condition;
        bool infinite = !condition || (condition->type == AST_BOOLEAN && condition->data.boolean_value);
        return infinite && !semantic_statement_breaks_loop(stmt->data.for_stmt.body);
    }
    if (stmt->type == AST_UNSAFE_CALL) {
        return semantic_statement_guarantees_return(stmt->data.unsafe_call.expression);
    }
    if (stmt->type == AST_POINT_BLOCK) {
        return semantic_statement_guarantees_return(stmt->data.point_block.body);
    }
    if (stmt->type == AST_FIXED_STATEMENT) {
        return semantic_statement_guarantees_return(stmt->data.fixed_statement.body);
    }
    if (stmt->type == AST_BLOCK) {
        for (int i = 0; i < stmt->data.block.statement_count; ++i) {
            if (semantic_statement_guarantees_return(stmt->data.block.statements[i])) {
                return true;
            }
        }
        return false;
    }
    if (stmt->type == AST_IF_STATEMENT && stmt->data.if_stmt.else_branch) {
        return semantic_statement_guarantees_return(stmt->data.if_stmt.then_branch) &&
               semantic_statement_guarantees_return(stmt->data.if_stmt.else_branch);
    }
    if (stmt->type == AST_SWITCH_STATEMENT) {
        if (!stmt->data.switch_stmt.default_case) {
            return false;
        }
        for (int i = 0; i < stmt->data.switch_stmt.case_count; i++) {
            ASTNode* clause = stmt->data.switch_stmt.cases[i];
            if (!clause) {
                return false;
            }
            bool clause_returns = false;
            for (int k = 0; k < clause->data.case_clause.statement_count; k++) {
                if (semantic_statement_guarantees_return(clause->data.case_clause.statements[k])) {
                    clause_returns = true;
                    break;
                }
            }
            if (!clause_returns) {
                return false;
            }
        }
        ASTNode* default_block = stmt->data.switch_stmt.default_case;
        for (int k = 0; k < default_block->data.block.statement_count; k++) {
            if (semantic_statement_guarantees_return(default_block->data.block.statements[k])) {
                return true;
            }
        }
        return false;
    }
    if (stmt->type == AST_TRY_STATEMENT) {
        if (stmt->data.try_stmt.finally_clause &&
            semantic_statement_guarantees_return(
                stmt->data.try_stmt.finally_clause->data.finally_clause.finally_block)) {
            return true;
        }
        if (!semantic_statement_guarantees_return(stmt->data.try_stmt.try_block)) {
            return false;
        }
        for (int i = 0; i < stmt->data.try_stmt.catch_clause_count; i++) {
            ASTNode* clause = stmt->data.try_stmt.catch_clauses ? stmt->data.try_stmt.catch_clauses[i] : NULL;
            if (!clause || !semantic_statement_guarantees_return(clause->data.catch_clause.catch_block)) {
                return false;
            }
        }
        return true;
    }
    return false;
}

static ASTNode* semantic_make_this_identifier(SemanticAnalyzer* analyzer, int line, int col) {
    ASTNode* node = ast_create_node_arena(AST_IDENTIFIER, line, col, analyzer->type_arena);
    if (node) {
        node->data.identifier_name = "this";
    }
    return node;
}

static ASTNode* semantic_make_this_member(SemanticAnalyzer* analyzer, int line, int col, const char* name) {
    ASTNode* member = ast_create_node_arena(AST_MEMBER_ACCESS, line, col, analyzer->type_arena);
    if (!member) {
        return NULL;
    }
    member->data.member_access.object = semantic_make_this_identifier(analyzer, line, col);
    if (!member->data.member_access.object) {
        return NULL;
    }
    member->data.member_access.member_name = (char*)name;
    member->data.member_access.resolved_builtin_member = KRT_BUILTIN_MEMBER_NONE;
    return member;
}

static bool semantic_rewrite_this_in_lambda(SemanticAnalyzer* analyzer, ASTNode* expr) {
    if (!analyzer || !expr || expr->type != AST_THIS) {
        return false;
    }
    expr->type = AST_IDENTIFIER;
    expr->data.identifier_name = "this";
    expr->resolved_type = (KrtSourceType){0};
    expr->declared_type = (KrtSourceType){0};
    expr->function_type = NULL;
    expr->is_implicit_field = 0;
    return true;
}

static bool semantic_rewrite_implicit_field_identifier(SemanticAnalyzer* analyzer, ASTNode* expr, const char* name) {
    if (!analyzer || !expr || !name) {
        return false;
    }
    ASTNode* object = semantic_make_this_identifier(analyzer, expr->line, expr->col);
    if (!object) {
        return false;
    }
    expr->type = AST_MEMBER_ACCESS;
    expr->data.member_access.object = object;
    expr->data.member_access.member_name = (char*)name;
    expr->data.member_access.resolved_class_name = NULL;
    expr->data.member_access.resolved_mangled_name = NULL;
    expr->data.member_access.resolved_is_array = false;
    expr->data.member_access.resolved_builtin_member = KRT_BUILTIN_MEMBER_NONE;
    expr->resolved_type = (KrtSourceType){0};
    expr->declared_type = (KrtSourceType){0};
    expr->function_type = NULL;
    expr->is_implicit_field = 0;
    return true;
}

static bool semantic_rewrite_implicit_field_assignment(SemanticAnalyzer* analyzer, ASTNode* stmt) {
    if (!analyzer || !stmt || stmt->type != AST_ASSIGNMENT) {
        return false;
    }
    const char* name = stmt->data.assignment.name;
    ASTNode* value = stmt->data.assignment.value;
    ASTNode* left = semantic_make_this_member(analyzer, stmt->line, stmt->col, name);
    if (!left) {
        return false;
    }
    stmt->type = AST_BINARY_OPERATION;
    stmt->data.binary_op.left = left;
    stmt->data.binary_op.operator= TOKEN_ASSIGN;
    stmt->data.binary_op.right = value;
    stmt->resolved_type = (KrtSourceType){0};
    stmt->is_implicit_field = 0;
    return true;
}

static KrtTokenType semantic_compound_base_operator(KrtTokenType op) {
    switch (op) {
    case TOKEN_PLUS_ASSIGN:
        return TOKEN_PLUS;
    case TOKEN_MINUS_ASSIGN:
        return TOKEN_MINUS;
    case TOKEN_MUL_ASSIGN:
        return TOKEN_MULTIPLY;
    case TOKEN_DIV_ASSIGN:
        return TOKEN_DIVIDE;
    case TOKEN_MOD_ASSIGN:
        return TOKEN_MODULO;
    case TOKEN_AND_ASSIGN:
        return TOKEN_BITWISE_AND;
    case TOKEN_OR_ASSIGN:
        return TOKEN_BITWISE_OR;
    case TOKEN_XOR_ASSIGN:
        return TOKEN_BITWISE_XOR;
    case TOKEN_LSHIFT_ASSIGN:
        return TOKEN_LSHIFT;
    case TOKEN_RSHIFT_ASSIGN:
        return TOKEN_RSHIFT;
    default:
        return TOKEN_EOF;
    }
}

static bool semantic_rewrite_implicit_field_compound_assignment(SemanticAnalyzer* analyzer, ASTNode* stmt) {
    if (!analyzer || !stmt || stmt->type != AST_COMPOUND_ASSIGNMENT) {
        return false;
    }
    const char* name = stmt->data.compound_assignment.name;
    ASTNode* value = stmt->data.compound_assignment.value;
    KrtTokenType base = semantic_compound_base_operator(stmt->data.compound_assignment.operator);
    if (base == TOKEN_EOF) {
        return false;
    }
    ASTNode* left = semantic_make_this_member(analyzer, stmt->line, stmt->col, name);
    ASTNode* right_member = semantic_make_this_member(analyzer, stmt->line, stmt->col, name);
    ASTNode* right = ast_create_node_arena(AST_BINARY_OPERATION, stmt->line, stmt->col, analyzer->type_arena);
    if (!left || !right_member || !right) {
        return false;
    }
    right->data.binary_op.left = right_member;
    right->data.binary_op.operator= base;
    right->data.binary_op.right = value;
    stmt->type = AST_BINARY_OPERATION;
    stmt->data.binary_op.left = left;
    stmt->data.binary_op.operator= TOKEN_ASSIGN;
    stmt->data.binary_op.right = right;
    stmt->resolved_type = (KrtSourceType){0};
    stmt->is_implicit_field = 0;
    return true;
}

static void semantic_predeclare_static_variable(SemanticAnalyzer* analyzer, ASTNode* decl) {
    if (!analyzer || !decl || decl->type != AST_STATIC_VARIABLE_DECLARATION) {
        return;
    }
    const char* name = decl->data.static_variable_decl.name;
    if (!name || symbol_table_lookup_current_scope(analyzer->symbol_table, name)) {
        return;
    }
    SymbolEntry* symbol = symbol_table_define(analyzer->symbol_table, name, SYMBOL_STATIC_FIELD, 0, NULL);
    if (!symbol) {
        return;
    }
    symbol->state = SYMBOL_FORWARD_REF;
    symbol->value_type = decl->data.static_variable_decl.type;
    symbol->is_const = decl->data.static_variable_decl.is_const;
    symbol->is_array = decl->data.static_variable_decl.is_array;
    symbol->access = decl->data.variable_decl.access;
    symbol->const_array_size = -1;
    ASTNode* size = decl->data.static_variable_decl.array_size;
    if (size) {
        long n;
        if (semantic_try_constant_int(analyzer, size, &n) && n >= 0) {
            symbol->const_array_size = n;
        }
    }
    ASTNode* value = decl->data.static_variable_decl.value;
    if (value && symbol->const_array_size < 0) {
        if (value->type == AST_ARRAY_LITERAL) {
            symbol->const_array_size = value->data.array_literal.element_count;
        } else if (value->type == AST_NEW_ARRAY_EXPRESSION) {
            long n;
            if (semantic_try_constant_int(analyzer, value->data.new_array_expr.size, &n) && n >= 0) {
                symbol->const_array_size = n;
            }
        }
    }
    symbol->is_initialized = 1;
    symbol->was_read = 0;
    symbol->source_type =
        decl->declared_type.token ? decl->declared_type : (KrtSourceType){.token = symbol->value_type};
}

static ASTNode* semantic_clone_imported_class(SemanticAnalyzer* analyzer, ASTNode* stmt) {
    if (!analyzer || !stmt || stmt->type != AST_CLASS_DECLARATION) {
        return NULL;
    }
    const char* name = stmt->data.class_decl.name;
    if (!name) {
        return NULL;
    }
    for (int i = 0; i < analyzer->imported_class_count; i++) {
        ASTNode* existing = analyzer->imported_class_declarations[i];
        if (existing && existing->data.class_decl.name && !strcmp(existing->data.class_decl.name, name)) {
            return existing;
        }
    }
    if (analyzer->imported_class_count == analyzer->imported_class_capacity) {
        if (!krt_capacity_can_grow(analyzer->imported_class_capacity, sizeof(*analyzer->imported_class_declarations))) {
            return NULL;
        }
        int capacity = analyzer->imported_class_capacity ? analyzer->imported_class_capacity * 2 : 8;
        ASTNode** classes = KRT_REALLOC(analyzer->imported_class_declarations, (size_t)capacity * sizeof(*classes));
        if (!classes) {
            return NULL;
        }
        analyzer->imported_class_declarations = classes;
        analyzer->imported_class_capacity = capacity;
    }
    ASTNode* clone = KrtAstClone(analyzer->type_arena, stmt);
    if (!clone) {
        return NULL;
    }
    analyzer->imported_class_declarations[analyzer->imported_class_count++] = clone;
    return clone;
}

static ASTNode* semantic_clone_class_layout(SemanticAnalyzer* analyzer, ASTNode* full) {
    ASTNode* layout = KrtAstClone(analyzer->type_arena, full);
    if (!layout) {
        return NULL;
    }
    ASTNode* body = layout->data.class_decl.body;
    if (body && body->type == AST_BLOCK) {
        int count = 0;
        for (int i = 0; i < body->data.block.statement_count; i++) {
            ASTNode* member = body->data.block.statements[i];
            if (member && member->type == AST_ACCESS_MODIFIER) {
                member = member->data.access_modifier.member;
            }
            if (member && member->type == AST_VARIABLE_DECLARATION) {
                count++;
            }
        }
        ASTNode** fields = count > 0 ? KrtArenaAlloc(analyzer->type_arena, (size_t)count * sizeof(*fields)) : NULL;
        if (count > 0 && !fields) {
            return NULL;
        }
        int index = 0;
        for (int i = 0; i < body->data.block.statement_count; i++) {
            ASTNode* member = body->data.block.statements[i];
            ASTNode* inner = member;
            if (inner && inner->type == AST_ACCESS_MODIFIER) {
                inner = inner->data.access_modifier.member;
            }
            if (inner && inner->type == AST_VARIABLE_DECLARATION) {
                fields[index++] = member;
            }
        }
        body->data.block.statements = fields;
        body->data.block.statement_count = count;
    }
    return layout;
}

static void semantic_attach_imported_classes(SemanticAnalyzer* analyzer, ASTNode* ast) {
    if (!analyzer || !ast || analyzer->imported_classes_attached || analyzer->imported_class_count == 0) {
        return;
    }
    if (ast->type != AST_PROGRAM && ast->type != AST_BLOCK) {
        return;
    }
    int old_count = ast->data.block.statement_count;
    for (int i = 0; i < old_count; i++) {
        if (ast->data.block.statements[i] == analyzer->imported_class_declarations[0]) {
            analyzer->imported_classes_attached = true;
            return;
        }
    }
    ASTNode** layouts = KRT_MALLOC((size_t)analyzer->imported_class_count * sizeof(*layouts));
    if (!layouts) {
        return;
    }
    int layout_count = 0;
    for (int i = 0; i < analyzer->imported_class_count; i++) {
        ASTNode* layout = semantic_clone_class_layout(analyzer, analyzer->imported_class_declarations[i]);
        if (layout) {
            layouts[layout_count++] = layout;
        }
    }
    int new_count = old_count + layout_count;
    ASTNode** statements = NULL;
    if (ast->is_arena_allocated) {
        statements = KrtArenaAlloc(analyzer->type_arena, (size_t)new_count * sizeof(*statements));
    } else {
        statements = KRT_MALLOC((size_t)new_count * sizeof(*statements));
    }
    if (!statements) {
        KRT_FREE(layouts);
        return;
    }
    for (int i = 0; i < old_count; i++) {
        statements[i] = ast->data.block.statements[i];
    }
    for (int i = 0; i < layout_count; i++) {
        statements[old_count + i] = layouts[i];
    }
    KRT_FREE(layouts);
    if (!ast->is_arena_allocated && ast->data.block.statements) {
        KRT_FREE(ast->data.block.statements);
    }
    ast->data.block.statements = statements;
    ast->data.block.statement_count = new_count;
    analyzer->imported_classes_attached = true;
}

static void semantic_record_tuple_binding(SemanticAnalyzer* analyzer, ASTNode* node, SymbolEntry* symbol,
                                          ASTNode* value) {
    if (!analyzer || !value) {
        return;
    }
    KrtSourceType* elements = NULL;
    int count = 0;
    if (value->type == AST_TUPLE_EXPRESSION) {
        count = value->data.tuple_expr.element_count;
        if (count > 0) {
            elements = KrtArenaAlloc(analyzer->type_arena, (size_t)count * sizeof(*elements));
            if (!elements) {
                return;
            }
            for (int i = 0; i < count; i++) {
                elements[i] = value->data.tuple_expr.elements[i]->resolved_type;
            }
        }
    } else if (value->type == AST_IDENTIFIER) {
        SymbolEntry* source = symbol_table_lookup_scope_chain(analyzer->symbol_table, value->data.identifier_name);
        if (source) {
            for (int i = 0; i < analyzer->tuple_binding_count; i++) {
                if (analyzer->tuple_bindings[i].symbol == source) {
                    elements = analyzer->tuple_bindings[i].elements;
                    count = analyzer->tuple_bindings[i].count;
                    break;
                }
            }
        }
    }
    if (!elements && count == 0) {
        return;
    }
    for (int i = 0; i < analyzer->tuple_binding_count; i++) {
        if ((node && analyzer->tuple_bindings[i].node == node) ||
            (symbol && analyzer->tuple_bindings[i].symbol == symbol)) {
            analyzer->tuple_bindings[i].node = node;
            analyzer->tuple_bindings[i].symbol = symbol;
            analyzer->tuple_bindings[i].elements = elements;
            analyzer->tuple_bindings[i].count = count;
            return;
        }
    }
    if (analyzer->tuple_binding_count == analyzer->tuple_binding_capacity) {
        if (!krt_capacity_can_grow(analyzer->tuple_binding_capacity, sizeof(*analyzer->tuple_bindings))) {
            return;
        }
        int capacity = analyzer->tuple_binding_capacity ? analyzer->tuple_binding_capacity * 2 : 8;
        SemanticTupleBinding* bindings = KRT_REALLOC(analyzer->tuple_bindings, (size_t)capacity * sizeof(*bindings));
        if (!bindings) {
            return;
        }
        analyzer->tuple_bindings = bindings;
        analyzer->tuple_binding_capacity = capacity;
    }
    SemanticTupleBinding* binding = &analyzer->tuple_bindings[analyzer->tuple_binding_count++];
    binding->node = node;
    binding->symbol = symbol;
    binding->elements = elements;
    binding->count = count;
}

static bool semantic_tuple_element_type(SemanticAnalyzer* analyzer, ASTNode* tuple, int index, KrtSourceType* out) {
    if (!analyzer || !tuple || !out || index < 0) {
        return false;
    }
    if (tuple->type == AST_TUPLE_EXPRESSION) {
        if (index >= tuple->data.tuple_expr.element_count) {
            return false;
        }
        *out = tuple->data.tuple_expr.elements[index]->resolved_type;
        return true;
    }
    SymbolEntry* symbol = NULL;
    if (tuple->type == AST_IDENTIFIER) {
        symbol = symbol_table_lookup_scope_chain(analyzer->symbol_table, tuple->data.identifier_name);
    }
    for (int i = 0; i < analyzer->tuple_binding_count; i++) {
        SemanticTupleBinding* binding = &analyzer->tuple_bindings[i];
        if ((symbol && binding->symbol == symbol) || (!symbol && binding->node == tuple)) {
            if (index >= binding->count) {
                return false;
            }
            *out = binding->elements[index];
            return true;
        }
    }
    return false;
}

static bool semantic_analyze_ternary_expression(SemanticAnalyzer* analyzer, ASTNode* expr) {
    ASTNode* condition = expr->data.ternary_op.condition;
    ASTNode* true_value = expr->data.ternary_op.true_value;
    ASTNode* false_value = expr->data.ternary_op.false_value;
    bool cond_ok = semantic_analyzer_analyze_expression(analyzer, condition);
    if (cond_ok && !semantic_require_bool_condition(analyzer, expr, condition)) {
        return false;
    }
    bool true_ok = semantic_analyzer_analyze_expression(analyzer, true_value);
    bool false_ok = semantic_analyzer_analyze_expression(analyzer, false_value);
    if (!cond_ok || !true_ok || !false_ok) {
        return false;
    }
    KrtTokenType left = semantic_array_element_type(analyzer, true_value);
    KrtTokenType right = semantic_array_element_type(analyzer, false_value);
    if (left != right && (left != TOKEN_EOF || right != TOKEN_EOF) && true_value->type != AST_NULL &&
        false_value->type != AST_NULL) {
        semantic_analyzer_add_error_at(analyzer, expr, "Conditional array operands must have the same element type");
        return false;
    }
    KrtSourceType a = true_value->resolved_type;
    KrtSourceType b = false_value->resolved_type;
    if (!semantic_types_compatible(analyzer, a, b)) {
        bool a_string = a.token == TOKEN_STRING || a.token == TOKEN_TYPE_STRING;
        bool b_string = b.token == TOKEN_STRING || b.token == TOKEN_TYPE_STRING;
        if (a_string || b_string) {
            semantic_analyzer_add_error_at(analyzer, expr,
                                           "Cannot convert between string and non-string values implicitly");
        } else {
            semantic_analyzer_add_error_at(analyzer, expr, "Incompatible value types");
        }
        return false;
    }
    if (true_value->type == AST_NULL) {
        expr->resolved_type = b;
        if (KrtSourceIsPointer(b)) {
            expr->resolved_type.nullable = true;
        }
    } else if (false_value->type == AST_NULL) {
        expr->resolved_type = a;
        if (KrtSourceIsPointer(a)) {
            expr->resolved_type.nullable = true;
        }
    } else if (left != TOKEN_EOF || right != TOKEN_EOF) {
        KrtSourceType element;
        if (semantic_array_element_source_type(analyzer, true_value, &element) ||
            semantic_array_element_source_type(analyzer, false_value, &element)) {
            expr->resolved_type = element;
        } else {
            expr->resolved_type = (KrtSourceType){.token = left != TOKEN_EOF ? left : right};
        }
    } else if (KrtSourceIsPointer(a) || KrtSourceIsPointer(b)) {
        expr->resolved_type = KrtSourceIsPointer(a) ? a : b;
        expr->resolved_type.nullable = a.nullable || b.nullable;
    } else if (a.token == TOKEN_IDENTIFIER && b.token == TOKEN_IDENTIFIER) {
        if (!a.type_name || !b.type_name || !strcmp(a.type_name, b.type_name) ||
            semantic_class_derives_from(analyzer, b.type_name, a.type_name)) {
            expr->resolved_type = a;
        } else {
            expr->resolved_type = b;
        }
    } else if (a.token == TOKEN_OBJECT || b.token == TOKEN_OBJECT) {
        expr->resolved_type = (KrtSourceType){.token = TOKEN_OBJECT};
    } else {
        KrtTokenType common = semantic_ternary_result_type(a.token, b.token);
        expr->resolved_type = (KrtSourceType){.token = common == TOKEN_UNKNOWN ? a.token : common};
    }
    return true;
}

static bool semantic_analyze_identifier_expression(SemanticAnalyzer* analyzer, ASTNode* expr) {
    const char* var_name = expr->data.identifier_name;
    if (!var_name) {
        semantic_analyzer_add_error_at(analyzer, expr, "Identifier is missing its name");
        return false;
    }
    if (!analyzer->is_unsafe_mode && var_name[0] == '_' && strncmp(var_name, "__lambda_", 9) != 0) {
        semantic_analyzer_add_error_at(
            analyzer, expr, "Direct access to internal symbol '%s' is restricted. Use unsafe(\"%s\", ...) instead.",
            var_name, var_name);
        return false;
    }
    SymbolEntry* symbol = semantic_lookup_value(analyzer, expr, var_name);
    if (!symbol) {
        semantic_analyzer_add_error_at(analyzer, expr, "Undefined identifier: %s", var_name);
        return false;
    }
    symbol->was_read = 1;
    if (symbol->type == SYMBOL_FIELD && analyzer->lambda_depth > 0) {
        if (!semantic_rewrite_implicit_field_identifier(analyzer, expr, var_name)) {
            semantic_analyzer_add_error_at(analyzer, expr, "Out of memory while capturing field '%s'", var_name);
            return false;
        }
        return semantic_analyze_member_access(analyzer, expr);
    }
    if (symbol->type == SYMBOL_VARIABLE || symbol->type == SYMBOL_FIELD) {
        expr->resolved_type = symbol->source_type;
    }
    if (symbol->type == SYMBOL_FUNCTION && symbol->source_type.token == TOKEN_FN) {
        expr->resolved_type = symbol->source_type;
        expr->is_function_reference = 1;
    }
    return true;
}
