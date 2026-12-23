#include "NameMangling.h"
#include "Accelerator.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int digit_count(int n) {
    if (n == 0) {
        return 1;
    }
    int count = 0;
    while (n > 0) {
        count++;
        n /= 10;
    }
    return count;
}

const char* KrtMangleTypeName(KrtTokenType type) {
    switch (type) {
    case TOKEN_INT8:
        return "h";
    case TOKEN_INT16:
        return "s";
    case TOKEN_INT32:
        return "i";
    case TOKEN_INT64:
        return "l";
    case TOKEN_UINT8:
        return "C";
    case TOKEN_UINT16:
        return "S";
    case TOKEN_UINT32:
        return "I";
    case TOKEN_UINT64:
        return "L";
    case TOKEN_FLOAT32:
        return "f";
    case TOKEN_FLOAT64:
        return "d";
    case TOKEN_BOOL:
        return "b";
    case TOKEN_CHAR:
        return "c";
    /*
     * `string` (TOKEN_TYPE_STRING, what the `string` keyword parses to) and a
     * string literal (TOKEN_STRING) must share one code: declarations mangle
     * the declared token while call sites mangle the inferred one, and if the
     * two differ the names stop matching.
     */
    case TOKEN_STRING:
    case TOKEN_TYPE_STRING:
        return "t";
    case TOKEN_VOID:
        return "v";
    default:
        break;
    }
    switch (type) {
#define KRT_INTEGER_WIDTH(bits)                                                                                        \
    case TOKEN_INT##bits:                                                                                              \
        return "i" #bits "_";                                                                                          \
    case TOKEN_UINT##bits:                                                                                             \
        return "u" #bits "_";
#include "../../../Core/Utils/IntegerWidths.def"
#undef KRT_INTEGER_WIDTH
    default:
        return "x";
    }
}

static int write_number(char* buffer, int n) {
    if (n == 0) {
        buffer[0] = '0';
        return 1;
    }

    char temp[16];
    int pos = 0;
    while (n > 0) {
        temp[pos++] = '0' + (n % 10);
        n /= 10;
    }

    for (int i = 0; i < pos; i++) {
        buffer[i] = temp[pos - 1 - i];
    }
    buffer[pos] = '\0';
    return pos;
}

static size_t calculate_namespace_length(const char** namespaces) {
    if (!namespaces) {
        return 0;
    }

    size_t total = 0;
    for (int i = 0; namespaces[i] != NULL; i++) {
        total += digit_count((int)strlen(namespaces[i]));
        total += strlen(namespaces[i]);
    }
    return total;
}

char* name_mangle_simple(const char* class_name, const char* member_name) {
    if (!class_name || !member_name) {
        return NULL;
    }

    size_t class_len = strlen(class_name);
    size_t member_len = strlen(member_name);
    size_t total_len = class_len + member_len + 3;

    char* mangled = (char*)KRT_MALLOC(total_len);
    if (!mangled) {
        return NULL;
    }

    snprintf(mangled, total_len, "%s__%s", class_name, member_name);
    return mangled;
}

char* name_mangle_constructor(const char* class_name, int parameter_count) {
    if (!class_name) {
        return NULL;
    }

    size_t class_len = strlen(class_name);
    char count_str[16];
    int written_count = snprintf(count_str, sizeof(count_str), "%d", parameter_count);
    if (written_count < 0 || (size_t)written_count >= sizeof(count_str)) {
        return NULL;
    }
    size_t count_len = strlen(count_str);
    size_t total_len = class_len + strlen("__0constructor_") + count_len + 1;
    if (total_len < class_len || total_len < count_len || total_len > SIZE_MAX - 1) {
        return NULL;
    }

    char* mangled = (char*)KRT_MALLOC(total_len);
    if (!mangled) {
        return NULL;
    }

    int written = snprintf(mangled, total_len, "%s__0constructor_%s", class_name, count_str);
    if (written < 0 || (size_t)written >= total_len) {
        KRT_FREE(mangled);
        return NULL;
    }
    return mangled;
}

char* name_mangle_names(const char** namespaces, const char* name) {
    if (!name) {
        return NULL;
    }

    size_t name_len = strlen(name);
    size_t ns_length = calculate_namespace_length(namespaces);

    size_t total_len = 2 + 1 + ns_length + digit_count((int)name_len) + name_len + 1 + 1;

    char* mangled = (char*)KRT_MALLOC(total_len);
    if (!mangled) {
        return NULL;
    }

    char* ptr = mangled;

    *ptr++ = '_';
    *ptr++ = 'Z';

    *ptr++ = 'N';

    if (namespaces) {
        for (int i = 0; namespaces[i] != NULL; i++) {
            size_t len = strlen(namespaces[i]);

            ptr += write_number(ptr, (int)len);

            memcpy(ptr, namespaces[i], len);
            ptr += len;
        }
    }

    size_t final_len = strlen(name);
    ptr += write_number(ptr, (int)final_len);
    memcpy(ptr, name, final_len);
    ptr += final_len;

    *ptr++ = 'E';
    *ptr = '\0';

    return mangled;
}

char* name_mangle_from_ast(ASTNode* namespace_node, const char* name) {
    if (!name) {
        return NULL;
    }

    if (!namespace_node) {
        return name_mangle_names(NULL, name);
    }

    const char** namespaces = NULL;
    int ns_count = 0;
    int ns_capacity = 8;

    namespaces = (const char**)KRT_MALLOC(sizeof(const char*) * (size_t)(ns_capacity + 1));
    if (!namespaces) {
        return NULL;
    }

    ASTNode* current = namespace_node;
    while (current && current->type == AST_NAMESPACE_DECLARATION) {
        if (ns_count >= ns_capacity) {
            ns_capacity *= 2;
            namespaces = (const char**)KRT_REALLOC(namespaces, sizeof(const char*) * (size_t)(ns_capacity + 1));
            if (!namespaces) {
                return NULL;
            }
        }

        namespaces[ns_count++] = current->data.namespace_decl.name;
        current = current->data.namespace_decl.body;
    }

    if (ns_count > 0) {
        namespaces[ns_count] = NULL;
        char* result = name_mangle_names(namespaces, name);
        KRT_FREE(namespaces);
        return result;
    } else {
        KRT_FREE(namespaces);
        return name_mangle_names(NULL, name);
    }
}

char* name_mangle_function(const char** namespaces, const char* function_name, const KrtTokenType* param_types,
                           int param_count) {

    char* base_mangled = name_mangle_names(namespaces, function_name);
    if (!base_mangled) {
        return NULL;
    }

    if (!param_types || param_count <= 0) {

        size_t base_len = strlen(base_mangled);
        char* result = (char*)KRT_MALLOC(base_len + 2);
        if (!result) {
            KRT_FREE(base_mangled);
            return NULL;
        }
        memcpy(result, base_mangled, base_len);
        result[base_len] = 'v';
        result[base_len + 1] = '\0';
        KRT_FREE(base_mangled);
        return result;
    }

    size_t param_encoding_len = 0;
    for (int i = 0; i < param_count; i++) {
        param_encoding_len += strlen(KrtMangleTypeName(param_types[i]));
    }

    size_t base_len = strlen(base_mangled);
    size_t total_len = base_len + param_encoding_len + 1;
    char* result = (char*)KRT_MALLOC(total_len);
    if (!result) {
        KRT_FREE(base_mangled);
        return NULL;
    }

    memcpy(result, base_mangled, base_len);
    KRT_FREE(base_mangled);

    char* ptr = result + base_len;
    for (int i = 0; i < param_count; i++) {
        const char* encoding = KrtMangleTypeName(param_types[i]);
        size_t length = strlen(encoding);
        memcpy(ptr, encoding, length);
        ptr += length;
    }
    *ptr = '\0';

    return result;
}

char* name_mangle_class_member(const char** namespaces, const char* class_name, const char* member_name) {
    if (!class_name || !member_name) {
        return NULL;
    }

    int ns_count = 0;
    if (namespaces) {
        while (namespaces[ns_count] != NULL) {
            ns_count++;
        }
    }

    const char** full_path = (const char**)KRT_MALLOC(sizeof(const char*) * (size_t)(ns_count + 2));
    if (!full_path) {
        return NULL;
    }

    for (int i = 0; i < ns_count; i++) {
        full_path[i] = namespaces[i];
    }
    full_path[ns_count] = class_name;
    full_path[ns_count + 1] = NULL;

    char* result = name_mangle_names(full_path, member_name);
    KRT_FREE(full_path);
    return result;
}

int name_demangle(const char* mangled_name, char*** out_names, int* out_count) {
    if (!mangled_name || !out_names || !out_count) {
        return 0;
    }

    if (strlen(mangled_name) < 2 || mangled_name[0] != '_' || mangled_name[1] != 'Z') {
        return 0;
    }

    const char* ptr = mangled_name + 2;
    *out_count = 0;
    *out_names = NULL;

    int capacity = 8;
    *out_names = (char**)KRT_MALLOC(sizeof(char*) * (size_t)capacity);
    if (!*out_names) {
        return 0;
    }

    if (*ptr == 'N') {
        ptr++;
    }

    while (*ptr && *ptr != 'E') {

        int length = 0;
        while (*ptr >= '0' && *ptr <= '9') {
            length = length * 10 + (*ptr - '0');
            ptr++;
        }

        if (length <= 0 || !*ptr) {

            name_demangle_free(*out_names, *out_count);
            *out_names = NULL;
            *out_count = 0;
            return 0;
        }

        /* The length prefix is attacker-controlled; never read past the end of
         * the mangled string. */
        size_t remaining = strlen(ptr);
        if ((size_t)length > remaining) {
            name_demangle_free(*out_names, *out_count);
            *out_names = NULL;
            *out_count = 0;
            return 0;
        }

        if (*out_count >= capacity) {
            capacity *= 2;
            *out_names = (char**)KRT_REALLOC(*out_names, sizeof(char*) * (size_t)capacity);
            if (!*out_names) {
                return 0;
            }
        }

        char* name = (char*)KRT_MALLOC((size_t)(length + 1));
        if (!name) {
            name_demangle_free(*out_names, *out_count);
            *out_names = NULL;
            *out_count = 0;
            return 0;
        }

        memcpy(name, ptr, (size_t)length);
        name[length] = '\0';
        (*out_names)[(*out_count)++] = name;
        ptr += length;
    }

    if (*ptr == 'E') {
        ptr++;
    }

    return 1;
}

void name_demangle_free(char** names, int count) {
    if (!names) {
        return;
    }

    for (int i = 0; i < count; i++) {
        if (names[i]) {
            KRT_FREE(names[i]);
        }
    }
    KRT_FREE(names);
}

/* Map a source-level type name to its canonical token for catch clauses and diagnostics. */
KrtTokenType KrtTokenFromTypeName(const char* name) {
    static const struct {
        const char* name;
        KrtTokenType token;
    } names[] = {
        {"int", TOKEN_INT32},       {"int32", TOKEN_INT32},   {"long", TOKEN_INT64},      {"int64", TOKEN_INT64},
        {"uint32", TOKEN_UINT32},   {"uint64", TOKEN_UINT64}, {"byte", TOKEN_UINT8},      {"uint8", TOKEN_UINT8},
        {"int8", TOKEN_INT8},       {"int16", TOKEN_INT16},   {"uint16", TOKEN_UINT16},   {"int128", TOKEN_INT128},
        {"uint128", TOKEN_UINT128}, {"float", TOKEN_FLOAT32}, {"float32", TOKEN_FLOAT32}, {"double", TOKEN_FLOAT64},
        {"float64", TOKEN_FLOAT64}, {"bool", TOKEN_BOOL},     {"char", TOKEN_CHAR},       {"string", TOKEN_TYPE_STRING},
        {"object", TOKEN_OBJECT},
    };
    if (!name || !name[0]) {
        return TOKEN_EOF;
    }
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (!strcmp(name, names[i].name)) {
            return names[i].token;
        }
    }
    return TOKEN_EOF;
}

int name_mangling_init(void) {
    return 1;
}

void name_mangling_cleanup(void) {
}

bool KrtAstBreaksCurrentLoop(const ASTNode* stmt) {
    if (!stmt) {
        return false;
    }
    switch (stmt->type) {
    case AST_BREAK_STATEMENT:
        return true;
    case AST_BLOCK:
        for (int i = 0; i < stmt->data.block.statement_count; i++) {
            if (KrtAstBreaksCurrentLoop(stmt->data.block.statements[i])) {
                return true;
            }
        }
        return false;
    case AST_IF_STATEMENT:
        return KrtAstBreaksCurrentLoop(stmt->data.if_stmt.then_branch) ||
               KrtAstBreaksCurrentLoop(stmt->data.if_stmt.else_branch);
    case AST_UNSAFE_CALL:
        return KrtAstBreaksCurrentLoop(stmt->data.unsafe_call.expression);
    case AST_POINT_BLOCK:
        return KrtAstBreaksCurrentLoop(stmt->data.point_block.body);
    case AST_FIXED_STATEMENT:
        return KrtAstBreaksCurrentLoop(stmt->data.fixed_statement.body);
    case AST_LOCK_STATEMENT:
        return KrtAstBreaksCurrentLoop(stmt->data.lock_stmt.body);
    case AST_USING_STATEMENT:
        return KrtAstBreaksCurrentLoop(stmt->data.using_stmt.body);
    case AST_TRY_STATEMENT:
        for (int i = 0; i < stmt->data.try_stmt.catch_clause_count; i++) {
            ASTNode* clause = stmt->data.try_stmt.catch_clauses[i];
            if (clause && KrtAstBreaksCurrentLoop(clause->data.catch_clause.catch_block)) {
                return true;
            }
        }
        return KrtAstBreaksCurrentLoop(stmt->data.try_stmt.try_block) ||
               (stmt->data.try_stmt.finally_clause &&
                KrtAstBreaksCurrentLoop(stmt->data.try_stmt.finally_clause->data.finally_clause.finally_block));
    default:
        return false;
    }
}

bool KrtAstStatementGuaranteesReturn(ASTNode* stmt) {
    if (!stmt) {
        return false;
    }
    if (stmt->type == AST_RETURN_STATEMENT) {
        return true;
    }
    if (stmt->type == AST_WHILE_STATEMENT) {
        ASTNode* condition = stmt->data.while_stmt.condition;
        return condition && condition->type == AST_BOOLEAN && condition->data.boolean_value &&
               !KrtAstBreaksCurrentLoop(stmt->data.while_stmt.body);
    }
    if (stmt->type == AST_UNSAFE_CALL) {
        return KrtAstStatementGuaranteesReturn(stmt->data.unsafe_call.expression);
    }
    if (stmt->type == AST_POINT_BLOCK) {
        return KrtAstStatementGuaranteesReturn(stmt->data.point_block.body);
    }
    if (stmt->type == AST_BLOCK) {
        for (int i = 0; i < stmt->data.block.statement_count; ++i) {
            if (KrtAstStatementGuaranteesReturn(stmt->data.block.statements[i])) {
                return true;
            }
        }
    }
    if (stmt->type == AST_IF_STATEMENT && stmt->data.if_stmt.else_branch) {
        return KrtAstStatementGuaranteesReturn(stmt->data.if_stmt.then_branch) &&
               KrtAstStatementGuaranteesReturn(stmt->data.if_stmt.else_branch);
    }
    if (stmt->type == AST_SWITCH_STATEMENT) {
        /* Every case, plus a default, must return. */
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
                if (KrtAstStatementGuaranteesReturn(clause->data.case_clause.statements[k])) {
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
            if (KrtAstStatementGuaranteesReturn(default_block->data.block.statements[k])) {
                return true;
            }
        }
        return false;
    }
    if (stmt->type == AST_TRY_STATEMENT) {
        return KrtAstStatementGuaranteesReturn(stmt->data.try_stmt.try_block);
    }
    return false;
}
