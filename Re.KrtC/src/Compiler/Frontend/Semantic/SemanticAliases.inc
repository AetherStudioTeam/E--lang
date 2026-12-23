/* Resolve using-alias targets and project namespace prefixes. */
static const char* semantic_using_alias_target(SemanticAnalyzer* analyzer, const char* name, char* buffer,
                                               size_t buffer_size) {
    if (!analyzer || !name || !buffer || buffer_size == 0) {
        return NULL;
    }
    for (int i = 0; i < analyzer->using_count; i++) {
        UsingDirective* directive = analyzer->using_directives[i];
        if (!directive || !directive->is_alias || !directive->alias || directive->path_length <= 0 ||
            !directive->namespace_path) {
            continue;
        }
        size_t alias_length = strlen(directive->alias);
        if (strncmp(name, directive->alias, alias_length) != 0) {
            continue;
        }
        if (name[alias_length] != '\0' && name[alias_length] != '.') {
            continue;
        }
        size_t length = 0;
        for (int j = 0; j < directive->path_length; j++) {
            const char* part = directive->namespace_path[j];
            if (!part) {
                return NULL;
            }
            size_t part_length = strlen(part);
            if (length + part_length + 2 >= buffer_size) {
                return NULL;
            }
            if (j > 0) {
                buffer[length++] = '.';
            }
            memcpy(buffer + length, part, part_length);
            length += part_length;
        }
        if (name[alias_length] == '.') {
            const char* rest = name + alias_length + 1;
            size_t rest_length = strlen(rest);
            if (length + rest_length + 2 >= buffer_size) {
                return NULL;
            }
            buffer[length++] = '.';
            memcpy(buffer + length, rest, rest_length);
            length += rest_length;
        }
        buffer[length] = '\0';
        return buffer;
    }
    return NULL;
}

static SymbolEntry* semantic_lookup_alias_symbol(SemanticAnalyzer* analyzer, const char* name) {
    char buffer[512];
    const char* target = semantic_using_alias_target(analyzer, name, buffer, sizeof(buffer));
    if (!target) {
        return NULL;
    }
    SymbolEntry* result = symbol_table_lookup_scope_chain(analyzer->symbol_table, target);
    if (!result && analyzer->global_symbol_table) {
        result = symbol_table_lookup(analyzer->global_symbol_table, target);
    }
    if (result) {
        return result;
    }
    const char* last = strrchr(target, '.');
    if (!last) {
        return NULL;
    }
    result = symbol_table_lookup_scope_chain(analyzer->symbol_table, last + 1);
    if (!result && analyzer->global_symbol_table) {
        result = symbol_table_lookup(analyzer->global_symbol_table, last + 1);
    }
    return result;
}

static bool using_path_has_project_prefix(const char* namespace_name, const UsingDirective* directive) {
    if (!namespace_name || !directive || !directive->namespace_path) {
        return false;
    }
    const char* current = namespace_name;
    int index = 0;
    while (*current) {
        const char* dot = strchr(current, '.');
        size_t length = dot ? (size_t)(dot - current) : strlen(current);
        if (index >= directive->path_length || !directive->namespace_path[index] ||
            strlen(directive->namespace_path[index]) != length ||
            strncmp(directive->namespace_path[index], current, length) != 0) {
            return false;
        }
        index++;
        if (!dot) {
            return true;
        }
        current = dot + 1;
    }
    return false;
}
