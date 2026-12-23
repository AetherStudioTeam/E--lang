typedef struct {
    int worst_conversion;
    int conversion_count;
    uint64_t width_distance;
} KrtMethodScore;

static KrtTokenType semantic_mangled_parameter_type(const char* suffix, int length) {
    if (length > 1) {
        long bits = 0;
        for (int i = 1; i < length - 1; i++) {
            if (suffix[i] < '0' || suffix[i] > '9') {
                return TOKEN_EOF;
            }
            bits = bits * 10 + (suffix[i] - '0');
            if (bits == 0 || bits > 128) {
                return TOKEN_EOF;
            }
        }
        return KrtTokenIntegerType((int)bits, suffix[0] == 'u');
    }
    switch (*suffix) {
    case 'c':
        return TOKEN_INT8;
    case 's':
        return TOKEN_INT16;
    case 'i':
        return TOKEN_INT32;
    case 'l':
        return TOKEN_INT64;
    case 'C':
        return TOKEN_UINT8;
    case 'S':
        return TOKEN_UINT16;
    case 'I':
        return TOKEN_UINT32;
    case 'L':
        return TOKEN_UINT64;
    case 'f':
        return TOKEN_FLOAT32;
    case 'd':
        return TOKEN_FLOAT64;
    case 'b':
        return TOKEN_BOOL;
    case 'r': /* legacy code, kept so old objects still demangle */
    case 't':
        return TOKEN_STRING;
    case 'v':
        return TOKEN_VOID;
    default:
        return TOKEN_EOF;
    }
}

static bool semantic_parameter_score(SemanticAnalyzer* analyzer, const SymbolEntry* method, const char* suffix,
                                     int argc, ASTNode* const* args, KrtMethodScore* score) {
    *score = (KrtMethodScore){0};
    if (argc == 0) {
        return !*suffix || strcmp(suffix, "v") == 0;
    }
    for (int k = 0; k < argc; k++) {
        if (!*suffix || !args || !args[k]) {
            return false;
        }
        KrtTokenType source = semantic_analyzer_infer_expression_type(analyzer, args[k]);
        KrtFunctionType* signature = method->source_type.function;
        KrtSourceType parameter = (signature && signature->parameters && signature->parameter_count == argc)
                                      ? signature->parameters[k]
                                      : (KrtSourceType){0};
        if (parameter.is_ref) {
            parameter.is_ref = false;
            if (!source_type_equal(parameter, args[k]->resolved_type)) {
                return false;
            }
        } else if (args[k]->is_ref_argument) {
            return false;
        }
        const char* expected = KrtMangleTypeName(source);
        int length = 1;
        if ((suffix[0] == 'i' || suffix[0] == 'u') && suffix[1] >= '0' && suffix[1] <= '9') {
            while (suffix[length] >= '0' && suffix[length] <= '9') {
                length++;
            }
            if (suffix[length] != '_') {
                return false;
            }
            length++;
        }
        if (strlen(expected) != (size_t)length || strncmp(suffix, expected, length) != 0) {
            KrtTokenType target = semantic_mangled_parameter_type(suffix, length);
            bool source_string = source == TOKEN_STRING || source == TOKEN_TYPE_STRING;
            bool target_string = target == TOKEN_STRING || target == TOKEN_TYPE_STRING;
            bool null_to_string = source == TOKEN_NULL && target_string;
            if (source_string != target_string && !null_to_string) {
                return false;
            }
            if (semantic_array_element_type(analyzer, args[k]) != TOKEN_EOF && !KrtSourceIsPointer(parameter)) {
                /* Changing an array element type would change the callee's indexing stride. */
                return false;
            }
            int source_bits = KrtTokenIntegerBits(source), target_bits = KrtTokenIntegerBits(target);
            int conversion = null_to_string ? 1 : 3;
            if (source == TOKEN_CHAR || source == TOKEN_BOOL) {
                source_bits = source == TOKEN_BOOL ? 1 : 8;
            }
            if (source_bits && target_bits) {
                bool source_unsigned = KrtTokenIsUnsigned(source) || source == TOKEN_CHAR || source == TOKEN_BOOL;
                bool target_unsigned = KrtTokenIsUnsigned(target);
                if ((source_unsigned == target_unsigned && target_bits >= source_bits) ||
                    (source_unsigned && !target_unsigned && target_bits > source_bits)) {
                    conversion = 1;
                }
                score->width_distance += (uint64_t)abs(target_bits - source_bits);
            } else if (source == TOKEN_FLOAT32 && target == TOKEN_FLOAT64) {
                conversion = 1;
            } else if (source_bits && (target == TOKEN_FLOAT32 || target == TOKEN_FLOAT64)) {
                conversion = 2;
            }
            if (conversion > score->worst_conversion) {
                score->worst_conversion = conversion;
            }
            score->conversion_count++;
        }
        suffix += length;
    }
    return !*suffix;
}

static bool semantic_method_score_better(KrtMethodScore score, KrtMethodScore best) {
    if (score.worst_conversion != best.worst_conversion) {
        return score.worst_conversion < best.worst_conversion;
    }
    if (score.conversion_count != best.conversion_count) {
        return score.conversion_count < best.conversion_count;
    }
    return score.width_distance < best.width_distance;
}

static SymbolEntry* semantic_lookup_method_by_arity(SemanticAnalyzer* analyzer, SymbolTable* nested,
                                                    const char* class_name, const char* method_name, int argc,
                                                    ASTNode* const* args) {
    if (!nested || !class_name || !method_name) {
        return NULL;
    }
    char* prefix = name_mangle_class_member(NULL, class_name, method_name);
    if (!prefix) {
        return NULL;
    }
    size_t plen = strlen(prefix);

    SymbolEntry* best = NULL;
    KrtMethodScore best_score = {INT_MAX, INT_MAX, UINT64_MAX};
    bool ambiguous = false;

    for (SymbolEntry* e = nested->global_scope->symbols; e; e = e->scope_next) {
        if (e->type != SYMBOL_FUNCTION || !e->name || strncmp(e->name, prefix, plen)) {
            continue;
        }
        KrtMethodScore score;
        if (!semantic_parameter_score(analyzer, e, e->name + plen, argc, args, &score)) {
            continue;
        }
        if (semantic_method_score_better(score, best_score)) {
            best_score = score;
            best = e;
            ambiguous = false;
        } else if (best && !semantic_method_score_better(best_score, score)) {
            ambiguous = true;
        }
    }

    KRT_FREE(prefix);
    if (ambiguous && best) {
        semantic_analyzer_add_error(analyzer, "Ambiguous overload: %s::%s", class_name, method_name);
    }
    return best;
}

/* Checks a call against a known function signature: arity always, argument
 * types only when both sides are known scalars. */
static bool semantic_check_call_signature(SemanticAnalyzer* analyzer, ASTNode* call_expr, SymbolEntry* function) {
    if (!analyzer || !call_expr || !function) {
        return true;
    }
    KrtFunctionType* fn = function->source_type.function;
    if (!fn) {
        return true;
    }
    call_expr->function_type = fn;
    call_expr->resolved_type = fn->result;
    if (fn->parameter_count != call_expr->data.call.argument_count) {
        semantic_analyzer_add_error_at(analyzer, call_expr, "Function '%s' expects %d argument(s), got %d",
                                       call_expr->data.call.name, fn->parameter_count,
                                       call_expr->data.call.argument_count);
        return false;
    }
    for (int i = 0; i < fn->parameter_count; i++) {
        KrtSourceType parameter = fn->parameters[i];
        if (parameter.token == TOKEN_EOF) {
            continue;
        }
        KrtTokenType arg_type = semantic_analyzer_infer_expression_type(analyzer, call_expr->data.call.arguments[i]);
        if (arg_type == TOKEN_UNKNOWN || arg_type == TOKEN_EOF || arg_type == TOKEN_NULL) {
            continue;
        }
        bool parameter_string = parameter.token == TOKEN_STRING || parameter.token == TOKEN_TYPE_STRING;
        bool arg_string = arg_type == TOKEN_STRING || arg_type == TOKEN_TYPE_STRING;
        if (parameter_string != arg_string) {
            semantic_analyzer_add_error_at(analyzer, call_expr,
                                           "Argument %d of '%s' cannot be passed to a %s parameter", i + 1,
                                           call_expr->data.call.name, parameter_string ? "string" : "non-string");
            return false;
        }
    }
    return true;
}

static bool semantic_resolve_method_call(SemanticAnalyzer* analyzer, ASTNode* call, const char* class_name) {
    const char* name = call->data.call.name;
    int count = call->data.call.argument_count;
    ASTNode** arguments = call->data.call.arguments;
    KrtTokenType* types = count ? KRT_MALLOC((size_t)count * sizeof(*types)) : NULL;
    if (count && !types) {
        semantic_analyzer_add_error(analyzer, "Memory allocation failed");
        return false;
    }
    for (int i = 0; i < count; i++) {
        if (!semantic_analyzer_analyze_expression(analyzer, arguments[i])) {
            KRT_FREE(types);
            return false;
        }
        types[i] = semantic_analyzer_infer_expression_type(analyzer, arguments[i]);
    }

    SymbolEntry* owner = semantic_analyzer_lookup_class(analyzer, class_name);
    for (int depth = 0; owner && depth < 64; depth++) {
        const char* path[2] = {owner->name, NULL};
        char* key = name_mangle_function(path, name, types, count);
        SymbolEntry* method = key ? semantic_lookup_exact_in_class(owner->nested_table, key) : NULL;
        KRT_FREE(key);
        if (!method) {
            method =
                semantic_lookup_method_by_arity(analyzer, owner->nested_table, owner->name, name, count, arguments);
        }
        if (!method) {
            method = semantic_lookup_method_in_global_class(analyzer, owner->name, name, count, arguments);
        }
        if (method && method->type == SYMBOL_FUNCTION) {
            KRT_FREE(types);
            if (!semantic_member_visible(analyzer, call, owner, method, name)) {
                return false;
            }
            if (!semantic_set_resolved_name(&call->data.call.resolved_class_name, owner->name) ||
                !semantic_set_resolved_name(&call->data.call.resolved_mangled_name, method->name)) {
                semantic_analyzer_add_error(analyzer, "Out of memory while resolving a method");
                return false;
            }
            call->data.call.is_instance_call = method->is_instance_method;
            return true;
        }
        owner = semantic_analyzer_lookup_class(analyzer, owner->base_class_name);
    }

    if (!call->data.call.object) {
        /* An unqualified call in a method may refer to a namespace function. */
        SymbolTable* table = analyzer->global_symbol_table ? analyzer->global_symbol_table : analyzer->symbol_table;
        SymbolEntry* global = symbol_table_lookup_scope_chain(table, name);
        if (!global) {
            char* key = name_mangle_function(NULL, name, types, count);
            global = key ? symbol_table_lookup_scope_chain(table, key) : NULL;
            KRT_FREE(key);
        }
        KRT_FREE(types);
        if (global && global->type == SYMBOL_FUNCTION) {
            return true;
        }
        semantic_analyzer_add_error_at(analyzer, call, "Undefined function: %s", name);
    } else {
        KRT_FREE(types);
        semantic_analyzer_add_error_at(analyzer, call, "Undefined method: %s.%s", class_name, name);
    }
    return false;
}

bool semantic_analyzer_analyze_function_call(SemanticAnalyzer* analyzer, ASTNode* call_expr) {
    if (!analyzer || !call_expr || call_expr->type != AST_CALL || !call_expr->data.call.name) {
        return false;
    }

    if (!call_expr->data.call.object &&
        (strcmp(call_expr->data.call.name, "KrtMalloc") == 0 || strcmp(call_expr->data.call.name, "KrtFree") == 0) &&
        analyzer->point_depth == 0) {
        semantic_analyzer_add_error_at(analyzer, call_expr, "%s can only be used inside a Point block",
                                       call_expr->data.call.name);
        return false;
    }

    char* func_name = NULL;

    if (strncmp(call_expr->data.call.name, "global::", 8) == 0) {
        call_expr->data.call.is_global_scope = 1;
        call_expr->data.call.name = call_expr->data.call.name + 8;
    }

    /* The Linux seed and native compiler share the standard library. */
    if (!call_expr->data.call.object) {
        const char* name = call_expr->data.call.name;
        int arity = 0;
        KrtTokenType result = TOKEN_INT64;
        if (!strcmp(name, "__krt_platform_write")) {
            arity = 3;
        } else if (!strcmp(name, "__krt_platform_map")) {
            arity = 1;
        } else if (!strcmp(name, "__krt_platform_unmap")) {
            arity = 2;
            result = TOKEN_INT32;
        } else if (!strcmp(name, "__krt_platform_exit")) {
            arity = 1;
            result = TOKEN_VOID;
        }
        if (arity) {
            if (call_expr->data.call.argument_count != arity) {
                semantic_analyzer_add_error_at(analyzer, call_expr, "%s expects %d arguments", name, arity);
                return false;
            }
            for (int i = 0; i < arity; ++i) {
                if (!semantic_analyzer_analyze_expression(analyzer, call_expr->data.call.arguments[i])) {
                    return false;
                }
            }
            call_expr->resolved_type = (KrtSourceType){.token = result};
            return true;
        }
    }

    if (strcmp(call_expr->data.call.name, "syscall") == 0) {
        for (int i = 0; i < call_expr->data.call.argument_count; i++) {
            if (!semantic_analyzer_analyze_expression(analyzer, call_expr->data.call.arguments[i])) {
                return false;
            }
        }
        if (call_expr->data.call.resolved_mangled_name) {
            KRT_FREE(call_expr->data.call.resolved_mangled_name);
            call_expr->data.call.resolved_mangled_name = NULL;
        }
        return true;
    }

    ASTNode* receiver = call_expr->data.call.object;
    const char* method_name = call_expr->data.call.name;
    const char* obj_name = receiver && receiver->type == AST_IDENTIFIER ? receiver->data.identifier_name : NULL;
    const char* inst_class = NULL;
    SymbolEntry* variable = NULL;
    if (obj_name) {
        variable = symbol_table_lookup_scope_chain(analyzer->symbol_table, obj_name);
        inst_class = variable ? variable->class_type_name : NULL;
    } else if (receiver) {
        if (!semantic_analyzer_analyze_expression(analyzer, receiver)) {
            return false;
        }
        inst_class = receiver->resolved_type.type_name;
    } else if (!call_expr->data.call.is_global_scope) {
        inst_class = semantic_analyzer_get_current_class_context(analyzer);
    }
    if (inst_class) {
        return semantic_resolve_method_call(analyzer, call_expr, inst_class);
    }

    if (receiver) {
        const char* class_name = obj_name;
        if (!class_name) {
            semantic_analyzer_add_error_at(analyzer, call_expr, "Class name is missing");
            return false;
        }
        if (strncmp(class_name, "global::", 8) == 0) {
            class_name += 8;
        }
        SymbolEntry* class_symbol = semantic_analyzer_lookup_class(analyzer, class_name);
        if (!class_symbol) {
            semantic_try_lazy_import_class(analyzer, class_name);
            class_symbol = semantic_analyzer_lookup_class(analyzer, class_name);
        }
        if (!class_symbol && !variable) {
            /* Neither an object nor a class: report the real problem. */
            semantic_analyzer_add_error_at(analyzer, call_expr, "Undefined variable: %s", obj_name);
            return false;
        }
        if (class_symbol) {
            for (int i = 0; i < call_expr->data.call.argument_count; i++) {
                if (!semantic_analyzer_analyze_expression(analyzer, call_expr->data.call.arguments[i])) {
                    return false;
                }
            }

            KrtTokenType* arg_types = NULL;
            if (call_expr->data.call.argument_count > 0) {
                arg_types = (KrtTokenType*)KRT_MALLOC(sizeof(KrtTokenType) * call_expr->data.call.argument_count);
                if (!arg_types) {
                    semantic_analyzer_add_error(analyzer, "Memory allocation failed");
                    return false;
                }
                for (int i = 0; i < call_expr->data.call.argument_count; i++) {
                    arg_types[i] = semantic_analyzer_infer_expression_type(analyzer, call_expr->data.call.arguments[i]);
                }
            }

            const char* ns_path[2] = {class_name, NULL};
            char* mangled_name =
                name_mangle_function(ns_path, method_name, arg_types, call_expr->data.call.argument_count);
            KRT_FREE(arg_types);

            SymbolEntry* method_symbol = NULL;
            if (mangled_name && class_symbol->nested_table) {
                method_symbol = semantic_lookup_exact_in_class(class_symbol->nested_table, mangled_name);
                if (!method_symbol) {
                    method_symbol = semantic_lookup_method_by_arity(analyzer, class_symbol->nested_table, class_name,
                                                                    method_name, call_expr->data.call.argument_count,
                                                                    call_expr->data.call.arguments);
                }
            }
            if (!method_symbol) {
                SymbolTable* gtable =
                    analyzer->global_symbol_table ? analyzer->global_symbol_table : analyzer->symbol_table;
                method_symbol = semantic_lookup_method_by_arity(analyzer, gtable, class_name, method_name,
                                                                call_expr->data.call.argument_count,
                                                                call_expr->data.call.arguments);
            }
            if (!method_symbol) {
                method_symbol = semantic_lookup_method_in_global_class(analyzer, class_name, method_name,
                                                                       call_expr->data.call.argument_count,
                                                                       call_expr->data.call.arguments);
            }
            if (method_symbol && method_symbol->type == SYMBOL_FUNCTION && method_symbol->access == TOKEN_PRIVATE) {
                const char* from_class = semantic_analyzer_get_current_class_context(analyzer);
                if (!from_class || strcmp(from_class, class_name) != 0) {
                    semantic_analyzer_add_error_at(analyzer, call_expr, "Cannot access private method '%s' of %s",
                                                   method_name, class_name);
                    KRT_FREE(mangled_name);
                    return false;
                }
            }
            if (method_symbol && method_symbol->type == SYMBOL_FUNCTION && method_symbol->name &&
                method_symbol->name[0] == '_' && method_symbol->name[1] == 'Z') {
                if (mangled_name) {
                    KRT_FREE(mangled_name);
                }
                mangled_name = KRT_STRDUP(method_symbol->name);

                KRT_FREE(call_expr->data.call.resolved_class_name);
                KRT_FREE(call_expr->data.call.resolved_mangled_name);
                call_expr->data.call.resolved_class_name = KRT_STRDUP(class_name);
                call_expr->data.call.resolved_mangled_name = mangled_name;
                return true;
            }
            if (mangled_name) {
                KRT_FREE(mangled_name);
            }
            semantic_analyzer_add_error_at(analyzer, call_expr, "Undefined method: %s.%s (names are case-sensitive)",
                                           class_name, method_name);
            return false;
        }

        if (strstr(method_name, "__") != NULL) {

            func_name = KRT_STRDUP(method_name);
        } else {

            func_name = name_mangle_simple(class_name, method_name);
            if (func_name) {
                if (call_expr->data.call.resolved_class_name) {
                    KRT_FREE(call_expr->data.call.resolved_class_name);
                }
                call_expr->data.call.resolved_class_name = KRT_STRDUP(class_name);
            }
        }
    } else {

        func_name = KRT_STRDUP(call_expr->data.call.name);
    }

    if (!func_name) {
        semantic_analyzer_add_error(analyzer, "Memory allocation failed for function name");
        return false;
    }

    SymbolEntry* symbol = symbol_table_lookup_scope_chain(analyzer->symbol_table, func_name);

    if (!symbol) {
        semantic_analyzer_add_error_at(analyzer, call_expr, "Undefined function: %s", func_name);
        KRT_FREE(func_name);
        return false;
    }

    if (symbol->type != SYMBOL_FUNCTION) {

        if (symbol->type == SYMBOL_VARIABLE) {
            if (symbol->source_type.token != TOKEN_FN) {
                semantic_analyzer_add_error_at(analyzer, call_expr, "'%s' is not a function", func_name);
                KRT_FREE(func_name);
                return false;
            }
            KRT_FREE(func_name);

            for (int i = 0; i < call_expr->data.call.argument_count; i++) {
                if (!semantic_analyzer_analyze_expression(analyzer, call_expr->data.call.arguments[i])) {
                    return false;
                }
            }
            return true;
        }

        semantic_analyzer_add_error_at(analyzer, call_expr, "%s is not a function", func_name);
        KRT_FREE(func_name);
        return false;
    }

    KRT_FREE(func_name);
    for (int i = 0; i < call_expr->data.call.argument_count; i++) {
        if (!semantic_analyzer_analyze_expression(analyzer, call_expr->data.call.arguments[i])) {
            return false;
        }
    }

    return semantic_check_call_signature(analyzer, call_expr, symbol);
}
