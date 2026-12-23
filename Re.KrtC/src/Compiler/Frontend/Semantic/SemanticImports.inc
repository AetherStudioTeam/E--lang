static bool import_krt_file(SemanticAnalyzer* analyzer, const char* file_path) {
    if (!analyzer || !file_path) {
        return false;
    }

    if (analyzer->input_file_path && strcmp(analyzer->input_file_path, file_path) == 0) {
        return true;
    }
    int imported_index = semantic_analyzer_find_imported_file(analyzer, file_path);
    if (imported_index >= 0) {
        if (!semantic_analyzer_register_imported_file(analyzer, file_path)) {
            semantic_analyzer_add_error(analyzer, "Using: unable to record imported source '%s'", file_path);
            return false;
        }
        if (analyzer->imported_source_failed[imported_index]) {
            semantic_analyzer_add_error(analyzer, "Using: imported source '%s' previously failed", file_path);
            return false;
        }
        return true;
    }

    KrtArena* import_arena = KrtArenaCreateLocal(KRT_ARENA_DEFAULT_BLOCK_SIZE);
    if (!import_arena) {
        semantic_analyzer_add_error(analyzer, "Using: unable to allocate memory while importing '%s'", file_path);
        return false;
    }
    ASTNode* imported_ast = KrtStdlibCacheClone(file_path, import_arena, false);
    if (!imported_ast) {
        KrtArenaDestroy(import_arena);
        semantic_analyzer_add_error(analyzer, "Using: unable to read or parse imported source '%s' (%s)", file_path,
                                    KrtStdlibCacheLastError() ? KrtStdlibCacheLastError() : "unknown reason");
        return false;
    }
    if (!semantic_analyzer_register_imported_file(analyzer, file_path)) {
        KrtArenaDestroy(import_arena);
        semantic_analyzer_add_error(analyzer, "Using: unable to record imported source '%s'", file_path);
        return false;
    }
    if (!semantic_analyzer_remember_imported_file(analyzer, file_path)) {
        KrtArenaDestroy(import_arena);
        semantic_analyzer_add_error(analyzer, "Using: unable to retain imported source '%s'", file_path);
        return false;
    }

    int initial_errors = analyzer->error_count;
    SymbolScope* import_scope = analyzer->global_symbol_table ? analyzer->global_symbol_table->current_scope : NULL;
    if (analyzer->global_symbol_table && analyzer->global_symbol_table->global_scope) {
        analyzer->global_symbol_table->current_scope = analyzer->global_symbol_table->global_scope;
    }
    if (imported_ast->type == AST_PROGRAM || imported_ast->type == AST_BLOCK) {
        for (int j = 0; j < imported_ast->data.block.statement_count; j++) {
            ASTNode* stmt = imported_ast->data.block.statements[j];
            if (!stmt) {
                continue;
            }
            if (stmt->type == AST_USING_DIRECTIVE) {
                /* Queue copied dependencies; the outer scan handles transitive imports without recursion. */
                semantic_analyzer_add_using_directive(analyzer, stmt);
                continue;
            }

            if (stmt->type == AST_FUNCTION_DECLARATION) {
                const char* func_name = stmt->data.function_decl.name;
                if (!func_name) {
                    semantic_analyzer_add_error(analyzer, "Imported function declaration has no name");
                    continue;
                }
                /* The entry point is registered by the file that defines it,
                 * not by the importing translation unit. */
                if (strcmp(func_name, "main") == 0) {
                    semantic_analyzer_add_warning(
                        analyzer, "Imported source '%s' declares main; the entry point comes from the main source",
                        file_path);
                    continue;
                }
                SymbolEntry* existing = symbol_table_lookup(analyzer->global_symbol_table, func_name);
                if (!existing) {
                    existing = symbol_table_define(analyzer->global_symbol_table, func_name, SYMBOL_FUNCTION, 0, NULL);
                    if (existing) {
                        existing->source_type = KrtSourceTypeClone(
                            analyzer->type_arena, (KrtSourceType){.token = TOKEN_FN, .function = stmt->function_type});
                        existing->value_type = stmt->data.function_decl.return_type;
                    }
                }
            } else if (stmt->type == AST_CLASS_DECLARATION) {
                const char* class_name = stmt->data.class_decl.name;
                if (class_name) {
                    SymbolEntry* existing = symbol_table_lookup(analyzer->global_symbol_table, class_name);
                    if (!existing) {
                        existing =
                            symbol_table_define(analyzer->global_symbol_table, class_name, SYMBOL_CLASS, 0, NULL);
                    }
                    ASTNode* imported_class = semantic_clone_imported_class(analyzer, stmt);
                    if (existing && imported_class && !existing->class_declaration) {
                        existing->class_declaration = imported_class;
                        existing->state = SYMBOL_DEFINED;
                        const char* base =
                            semantic_qualified_name(analyzer, imported_class->data.class_decl.base_class);
                        if (base && !existing->base_class_name) {
                            semantic_set_resolved_name(&existing->base_class_name, base);
                        }
                    }

                    ASTNode* body = stmt->data.class_decl.body;
                    if (existing && body && body->type == AST_BLOCK) {
                        struct SymbolScope* prev_scope =
                            symbol_table_enter_nested_scope(analyzer->global_symbol_table, existing);
                        for (int k = 0; k < body->data.block.statement_count; k++) {
                            ASTNode* member = body->data.block.statements[k];
                            if (!member) {
                                continue;
                            }
                            if (member->type == AST_ACCESS_MODIFIER) {
                                member = member->data.access_modifier.member;
                                if (!member) {
                                    continue;
                                }
                            }
                            if (member->type == AST_VARIABLE_DECLARATION) {
                                const char* field_name = member->data.variable_decl.name;
                                if (field_name) {
                                    SymbolEntry* field =
                                        symbol_table_lookup_current_scope(analyzer->global_symbol_table, field_name);
                                    if (!field) {
                                        field = symbol_table_define(analyzer->global_symbol_table, field_name,
                                                                    SYMBOL_FIELD, 0, NULL);
                                    }
                                    if (field) {
                                        KrtSourceType field_type = member->declared_type;
                                        if (!field_type.token) {
                                            field_type.token = member->data.variable_decl.type;
                                        }
                                        field->source_type = KrtSourceTypeClone(analyzer->type_arena, field_type);
                                        field->value_type = member->data.variable_decl.type;
                                        field->is_array = member->data.variable_decl.is_array;
                                        field->is_initialized = 1;
                                        field->was_read = 0;
                                        if (field_type.token == TOKEN_IDENTIFIER && field_type.type_name) {
                                            field->class_type_name = KRT_STRDUP(field_type.type_name);
                                            if (!field->class_type_name) {
                                                semantic_analyzer_add_error(
                                                    analyzer, "Out of memory while naming imported field type");
                                            }
                                        }
                                    }
                                }
                                continue;
                            }
                            const char* mname = NULL;
                            KrtTokenType* ptypes = NULL;
                            int pcount = 0;
                            if (member->type == AST_STATIC_FUNCTION_DECLARATION) {
                                mname = member->data.static_function_decl.name;
                                ptypes = member->data.static_function_decl.parameter_types;
                                pcount = member->data.static_function_decl.parameter_count;
                            } else if (member->type == AST_FUNCTION_DECLARATION) {
                                mname = member->data.function_decl.name;
                                ptypes = member->data.function_decl.parameter_types;
                                pcount = member->data.function_decl.parameter_count;
                            }
                            if (!mname) {
                                continue;
                            }

                            KrtTokenType ret_type = TOKEN_INT32;
                            if (member->type == AST_STATIC_FUNCTION_DECLARATION) {
                                ret_type = member->data.static_function_decl.return_type;
                            } else if (member->type == AST_FUNCTION_DECLARATION) {
                                ret_type = member->data.function_decl.return_type;
                            }

                            const char* ns_path[2] = {class_name, NULL};
                            char* key = name_mangle_function(ns_path, mname, ptypes, pcount);
                            if (key) {
                                SymbolEntry* fsym =
                                    symbol_table_lookup_current_scope(analyzer->global_symbol_table, key);
                                if (!fsym) {
                                    fsym = symbol_table_define(analyzer->global_symbol_table, key, SYMBOL_FUNCTION, 0,
                                                               NULL);
                                }
                                if (fsym) {
                                    fsym->value_type = ret_type;
                                    fsym->source_type = KrtSourceTypeClone(
                                        analyzer->type_arena,
                                        (KrtSourceType){.token = TOKEN_FN, .function = member->function_type});
                                }
                                KRT_FREE(key);
                            }
                            char* full_name = name_mangle_simple(class_name, mname);
                            SymbolEntry* alias_sym =
                                full_name ? symbol_table_lookup_current_scope(analyzer->global_symbol_table, full_name)
                                          : NULL;
                            bool alias_is_new = false;
                            if (full_name && !alias_sym) {
                                alias_sym = symbol_table_define(analyzer->global_symbol_table, full_name,
                                                                SYMBOL_FUNCTION, 0, NULL);
                                alias_is_new = alias_sym != NULL;
                            }
                            /* Keep the first definition: a later overload must not
                             * overwrite the name's type (13-2). */
                            if (alias_sym && alias_is_new) {
                                alias_sym->value_type = ret_type;
                                alias_sym->source_type = KrtSourceTypeClone(
                                    analyzer->type_arena,
                                    (KrtSourceType){.token = TOKEN_FN, .function = member->function_type});
                            }
                            KRT_FREE(full_name);
                            SymbolEntry* bare_sym =
                                symbol_table_lookup_current_scope(analyzer->global_symbol_table, mname);
                            bool bare_is_new = false;
                            if (!bare_sym) {
                                bare_sym =
                                    symbol_table_define(analyzer->global_symbol_table, mname, SYMBOL_FUNCTION, 0, NULL);
                                bare_is_new = bare_sym != NULL;
                            }
                            if (bare_sym && bare_is_new) {
                                bare_sym->value_type = ret_type;
                                bare_sym->source_type = KrtSourceTypeClone(
                                    analyzer->type_arena,
                                    (KrtSourceType){.token = TOKEN_FN, .function = member->function_type});
                            }
                        }
                        symbol_table_exit_nested_scope(analyzer->global_symbol_table, prev_scope);
                    }
                }
            }
        }
    }

    if (analyzer->global_symbol_table && import_scope) {
        analyzer->global_symbol_table->current_scope = import_scope;
    }
    KrtArenaDestroy(import_arena);
    bool success = analyzer->error_count == initial_errors;
    imported_index = semantic_analyzer_find_imported_file(analyzer, file_path);
    if (imported_index >= 0) {
        analyzer->imported_source_failed[imported_index] = !success;
    } else if (!success) {
        semantic_analyzer_add_error(analyzer, "Using: imported source '%s' is not registered", file_path);
    }
    return success;
}

static int compare_import_paths(const void* left, const void* right) {
    const char* const* a = (const char* const*)left;
    const char* const* b = (const char* const*)right;
    return strcmp(*a, *b);
}

static bool import_namespace_folder(SemanticAnalyzer* analyzer, const char* folder_path) {
    if (!analyzer || !folder_path) {
        return false;
    }

    int initial_errors = analyzer->error_count;
    DIR* directory = opendir(folder_path);
    if (!directory) {
        semantic_analyzer_add_error(analyzer, "Using: cannot open namespace directory '%s'", folder_path);
        return false;
    }

    char** paths = NULL;
    int count = 0;
    int capacity = 0;
    bool success = true;
    struct dirent* entry;
    for (;;) {
        errno = 0;
        entry = readdir(directory);
        if (!entry) {
            if (errno != 0) {
                success = false;
            }
            break;
        }
        const char* name = entry->d_name;
        size_t length = strlen(name);
        if (name[0] == '.' || length <= 4 || strcmp(name + length - 4, ".krt") != 0) {
            continue;
        }

        char path[PATH_MAX];
        int path_length = snprintf(path, sizeof(path), "%s/%s", folder_path, name);
        struct stat st;
        if (path_length < 0 || (size_t)path_length >= sizeof(path) || stat(path, &st) != 0) {
            /* Skip the bad entry and keep importing the rest of the folder. */
            success = false;
            continue;
        }
        if (!S_ISREG(st.st_mode)) {
            continue;
        }
        if (count == capacity) {
            if (!krt_capacity_can_grow(capacity, sizeof(*paths))) {
                success = false;
                break;
            }
            int new_capacity = capacity == 0 ? 8 : capacity * 2;
            char** new_paths = KRT_REALLOC(paths, (size_t)new_capacity * sizeof(*new_paths));
            if (!new_paths) {
                success = false;
                break;
            }
            paths = new_paths;
            capacity = new_capacity;
        }
        paths[count] = KRT_STRDUP(path);
        if (!paths[count]) {
            success = false;
            break;
        }
        count++;
    }

    if (closedir(directory) != 0) {
        success = false;
    }
    if (success && count == 0) {
        semantic_analyzer_add_error(analyzer, "Using: namespace directory '%s' contains no .krt files", folder_path);
        success = false;
    }
    if (success) {
        qsort(paths, (size_t)count, sizeof(*paths), compare_import_paths);
        for (int i = 0; i < count; i++) {
            if (!import_krt_file(analyzer, paths[i])) {
                success = false;
            }
        }
    }
    if (!success && analyzer->error_count == initial_errors) {
        semantic_analyzer_add_error(analyzer, "Using: failed to enumerate namespace directory '%s'", folder_path);
    }
    for (int i = 0; i < count; i++) {
        KRT_FREE(paths[i]);
    }
    KRT_FREE(paths);
    return success;
}
