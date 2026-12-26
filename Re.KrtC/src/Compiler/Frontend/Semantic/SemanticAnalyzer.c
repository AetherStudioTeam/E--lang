#include "SemanticAnalyzer.h"
#include "../../Pipeline/CompilerPipeline.h"
#include "NameMangling.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdarg.h>
#include <errno.h>
#include <unistd.h>
#include <limits.h>
#include <stdint.h>
#include <sys/stat.h>
#include <dirent.h>
static bool import_krt_file(SemanticAnalyzer* analyzer, const char* file_path);
static void lib_index_free(SemanticAnalyzer* analyzer);
static bool semantic_try_lazy_import_class(SemanticAnalyzer* analyzer, const char* class_name);

#define KRT_SEMANTIC_STACKALLOC_PROVENANCE 1

KrtTokenType KrtTokenFromTypeName(const char* name);
static bool semantic_expression_is_stackalloc(SemanticAnalyzer* analyzer, ASTNode* expr) {
    if (!analyzer || !expr) {
        return false;
    }
    switch (expr->type) {
    case AST_STACKALLOC_EXPRESSION:
        return true;
    case AST_CAST_EXPRESSION:
        return semantic_expression_is_stackalloc(analyzer, expr->data.cast_expr.expression);
    case AST_UNSAFE_CALL:
        return !expr->data.unsafe_call.is_block &&
               semantic_expression_is_stackalloc(analyzer, expr->data.unsafe_call.expression);
    case AST_IDENTIFIER: {
        const char* name = expr->data.identifier_name;
        if (!name) {
            return false;
        }
        SymbolEntry* symbol = symbol_table_lookup_scope_chain(analyzer->symbol_table, name);
        if (!symbol && analyzer->global_symbol_table) {
            symbol = symbol_table_lookup_scope_chain(analyzer->global_symbol_table, name);
        }
        return symbol && symbol->type == SYMBOL_VARIABLE && symbol->stack_offset == KRT_SEMANTIC_STACKALLOC_PROVENANCE;
    }
    case AST_TERNARY_OPERATION:
        return semantic_expression_is_stackalloc(analyzer, expr->data.ternary_op.true_value) ||
               semantic_expression_is_stackalloc(analyzer, expr->data.ternary_op.false_value);
    case AST_BINARY_OPERATION:
        return expr->data.binary_op.operator == TOKEN_NULL_COALESCING &&
               (semantic_expression_is_stackalloc(analyzer, expr->data.binary_op.left) ||
                semantic_expression_is_stackalloc(analyzer, expr->data.binary_op.right));
    default:
        return false;
    }
}

#include "Core/Utils/KrtCommon.h"
#include "Accelerator.h"
#include "../Lexer/Tokenizer.h"
#include "../Parser/Parser.h"

/* True when `capacity` can be doubled (or started at 8) without overflowing
 * size_t for an array of `element_size` bytes. */
static inline bool krt_capacity_can_grow(int capacity, size_t element_size) {
    if (capacity < 0 || element_size == 0) {
        return false;
    }
    size_t doubled = capacity == 0 ? 8u : (size_t)capacity * 2u;
    return doubled <= SIZE_MAX / element_size;
}

static bool semantic_analyzer_register_builtins(SemanticAnalyzer* analyzer) {
    if (!analyzer || !analyzer->symbol_table) {
        return false;
    }
    if (symbol_table_lookup(analyzer->symbol_table, "timer_start")) {
        return true;
    }
    static const char* const names[] = {"timer_start",       "timer_start_int", "timer_elapsed",
                                        "timer_elapsed_int", "timer_current",   "timer_current_int"};
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (!symbol_table_define(analyzer->symbol_table, names[i], SYMBOL_FUNCTION, 0, NULL)) {
            return false;
        }
    }
    return true;
}

SemanticAnalyzer* semantic_analyzer_create(void) {
    SemanticAnalyzer* analyzer = KRT_CALLOC(1, sizeof(*analyzer));
    if (!analyzer) {
        return NULL;
    }
    analyzer->symbol_table = symbol_table_create();
    if (!analyzer->symbol_table) {
        goto allocation_failed;
    }
    analyzer->global_symbol_table = analyzer->symbol_table;
    analyzer->require_entry_point = true;
    if (!semantic_analyzer_register_builtins(analyzer)) {
        goto allocation_failed;
    }

    analyzer->class_stack_capacity = 8;
    analyzer->class_name_stack = KRT_CALLOC(analyzer->class_stack_capacity, sizeof(*analyzer->class_name_stack));
    if (!analyzer->class_name_stack) {
        goto allocation_failed;
    }
    analyzer->generic_registry = generics_create_registry();
    if (!analyzer->generic_registry) {
        goto allocation_failed;
    }
    analyzer->type_arena = KrtArenaCreateLocal(KRT_ARENA_DEFAULT_BLOCK_SIZE);
    if (!analyzer->type_arena) {
        goto allocation_failed;
    }
    analyzer->using_capacity = 16;
    analyzer->using_directives = KRT_CALLOC(analyzer->using_capacity, sizeof(*analyzer->using_directives));
    if (!analyzer->using_directives) {
        goto allocation_failed;
    }
    analyzer->error_report = KrtErrorReportCreate();
    if (!analyzer->error_report) {
        goto allocation_failed;
    }
    return analyzer;

allocation_failed:
    semantic_analyzer_destroy(analyzer);
    return NULL;
}

void semantic_analyzer_destroy(SemanticAnalyzer* analyzer) {
    if (!analyzer) {
        return;
    }

    KrtArenaDestroy(analyzer->type_arena);
    if (analyzer->symbol_table) {
        symbol_table_destroy(analyzer->symbol_table);
        analyzer->symbol_table = NULL;
    }

    if (analyzer->class_name_stack) {
        for (int i = 0; i < analyzer->class_stack_size; i++) {
            if (analyzer->class_name_stack[i]) {
                char* name = analyzer->class_name_stack[i];
                analyzer->class_name_stack[i] = NULL;
                KRT_FREE(name);
            }
        }
        char** stack = analyzer->class_name_stack;
        analyzer->class_name_stack = NULL;
        KRT_FREE(stack);
    }

    if (analyzer->generic_registry && !analyzer->generic_registry_shared) {
        generics_destroy_registry(analyzer->generic_registry);
        analyzer->generic_registry = NULL;
    }

    if (analyzer->using_directives) {
        for (int i = 0; i < analyzer->using_count; i++) {
            UsingDirective* directive = analyzer->using_directives[i];
            if (directive) {
                if (directive->alias) {
                    KRT_FREE(directive->alias);
                }
                if (directive->namespace_path) {
                    for (int j = 0; j < directive->path_length; j++) {
                        KRT_FREE(directive->namespace_path[j]);
                    }
                    KRT_FREE(directive->namespace_path);
                }
                KRT_FREE(directive);
            }
        }
        KRT_FREE(analyzer->using_directives);
    }

    for (int i = 0; i < analyzer->project_namespace_count; i++) {
        KRT_FREE(analyzer->project_namespace_names[i]);
    }
    KRT_FREE(analyzer->project_namespace_names);
    for (int i = 0; i < analyzer->imported_source_count; i++) {
        KRT_FREE(analyzer->imported_source_paths[i]);
    }
    KRT_FREE(analyzer->imported_source_paths);
    KRT_FREE(analyzer->imported_source_failed);
    KRT_FREE(analyzer->imported_class_declarations);
    KRT_FREE(analyzer->const_symbols);
    KRT_FREE(analyzer->const_values);
    KRT_FREE(analyzer->tuple_bindings);

    if (analyzer->error_report) {
        KrtErrorReportDestroy(analyzer->error_report);
        analyzer->error_report = NULL;
    }

    if (analyzer->input_file_path) {
        KRT_FREE(analyzer->input_file_path);
        analyzer->input_file_path = NULL;
    }

    if (analyzer->libs_path) {
        KRT_FREE(analyzer->libs_path);
        analyzer->libs_path = NULL;
    }

    lib_index_free(analyzer);

    KRT_FREE(analyzer->entry_point_name);
    analyzer->entry_point_name = NULL;
    KRT_FREE(analyzer);
}

void semantic_analyzer_set_pipeline(SemanticAnalyzer* analyzer, void* pipeline) {
    if (!analyzer) {
        return;
    }
    analyzer->pipeline = pipeline;
}

bool semantic_analyzer_register_imported_file(SemanticAnalyzer* analyzer, const char* file_path) {
    if (!analyzer || !file_path || !analyzer->pipeline) {
        return false;
    }

    return KrtCompilePipelineAddImportedFile(analyzer->pipeline, file_path);
}

static void collect_exports_from_node(SemanticAnalyzer* analyzer, ASTNode* node) {
    if (!analyzer || !node) {
        return;
    }

    switch (node->type) {
    case AST_FUNCTION_DECLARATION:
    case AST_STATIC_FUNCTION_DECLARATION: {
        const char* name = (node->type == AST_FUNCTION_DECLARATION) ? node->data.function_decl.name
                                                                    : node->data.static_function_decl.name;
        if (name) {
            SymbolEntry* existing = symbol_table_lookup(analyzer->global_symbol_table, name);
            if (!existing) {
                SymbolEntry* sym = symbol_table_define(analyzer->global_symbol_table, name, SYMBOL_FUNCTION, 0, NULL);
                /* M1: 预登记只算占位(FORWARD_REF), 不能是 DEFINED ——
                     * 否则本体文件预登记时撞 "already defined"; 且跨文件
                     * 引用方也能凭此条目通过查找 */
                if (sym) {
                    sym->state = SYMBOL_FORWARD_REF;
                    sym->source_type = KrtSourceTypeClone(
                        analyzer->type_arena, (KrtSourceType){.token = TOKEN_FN, .function = node->function_type});
                    sym->value_type = node->data.function_decl.return_type;
                }
            } else if (existing->type == SYMBOL_FUNCTION && existing->source_type.function && node->function_type) {
                KrtFunctionType* a = existing->source_type.function;
                KrtFunctionType* b = node->function_type;
                bool same = a->parameter_count == b->parameter_count;
                if (same) {
                    for (int k = 0; k < a->parameter_count; k++) {
                        if (KrtSourceStorage(a->parameters[k]) != KrtSourceStorage(b->parameters[k])) {
                            same = false;
                            break;
                        }
                    }
                }
                if (!same) {
                    semantic_analyzer_add_error(analyzer, "Conflicting cross-file definition of '%s'", name);
                }
            }
        }
        break;
    }
    case AST_CLASS_DECLARATION: {
        /* Project precollection is deliberately limited to free-function
         * signatures.  Classes may follow a semicolon namespace declaration
         * while still appearing as top-level AST nodes, so only their owning
         * namespace analysis can select the correct symbol table. */
        break;
    }
    case AST_NAMESPACE_DECLARATION: {
        ASTNode* body = node->data.namespace_decl.body;
        if (body && body->type == AST_BLOCK) {
            for (int i = 0; i < body->data.block.statement_count; i++) {
                ASTNode* child = body->data.block.statements[i];
                /* Namespace classes belong to the namespace's nested symbol
                 * table.  Registering them here in the global table makes
                 * their real declaration look like a duplicate.  Functions
                 * are safe forward exports, and nested namespaces recurse. */
                if (child &&
                    (child->type == AST_FUNCTION_DECLARATION || child->type == AST_STATIC_FUNCTION_DECLARATION ||
                     child->type == AST_NAMESPACE_DECLARATION)) {
                    collect_exports_from_node(analyzer, child);
                }
            }
        }
        break;
    }
    default:
        break;
    }
}

static void collect_project_namespaces_recursive(SemanticAnalyzer* analyzer, ASTNode* node, int depth) {
    if (!analyzer || !node) {
        return;
    }
    if (depth > 64) {
        analyzer->project_namespace_collection_failed = true;
        return;
    }
    if (node->type == AST_PROGRAM || node->type == AST_BLOCK) {
        for (int i = 0; i < node->data.block.statement_count; i++) {
            collect_project_namespaces_recursive(analyzer, node->data.block.statements[i], depth + 1);
        }
        return;
    }
    if (node->type != AST_NAMESPACE_DECLARATION) {
        return;
    }

    const char* name = node->data.namespace_decl.name;
    if (name) {
        for (int i = 0; i < analyzer->project_namespace_count; i++) {
            if (strcmp(analyzer->project_namespace_names[i], name) == 0) {
                goto collect_children;
            }
        }
        if (analyzer->project_namespace_count == analyzer->project_namespace_capacity) {
            if (!krt_capacity_can_grow(analyzer->project_namespace_capacity,
                                       sizeof(*analyzer->project_namespace_names))) {
                analyzer->project_namespace_collection_failed = true;
                return;
            }
            int capacity = analyzer->project_namespace_capacity == 0 ? 8 : analyzer->project_namespace_capacity * 2;
            char** names = KRT_REALLOC(analyzer->project_namespace_names, (size_t)capacity * sizeof(*names));
            if (!names) {
                analyzer->project_namespace_collection_failed = true;
                return;
            }
            analyzer->project_namespace_names = names;
            analyzer->project_namespace_capacity = capacity;
        }
        char* copy = KRT_STRDUP(name);
        if (!copy) {
            analyzer->project_namespace_collection_failed = true;
            return;
        }
        analyzer->project_namespace_names[analyzer->project_namespace_count++] = copy;
    }

collect_children:
    collect_project_namespaces_recursive(analyzer, node->data.namespace_decl.body, depth + 1);
}

void semantic_analyzer_collect_project_namespaces(SemanticAnalyzer* analyzer, ASTNode* node) {
    collect_project_namespaces_recursive(analyzer, node, 0);
}

void semantic_analyzer_collect_exports(SemanticAnalyzer* analyzer, ASTNode* ast) {
    if (!analyzer || !ast) {
        return;
    }
    if (analyzer->error_report && analyzer->error_report_baseline_set) {
        if (analyzer->error_report->error_count > analyzer->error_report_baseline_errors) {
            analyzer->error_report->error_count = analyzer->error_report_baseline_errors;
        }
        analyzer->error_report->warning_count = analyzer->error_report_baseline_warnings;
    }

    semantic_analyzer_collect_project_namespaces(analyzer, ast);
    analyzer->project_namespaces_collected_from_exports = true;

    if (ast->type == AST_PROGRAM || ast->type == AST_BLOCK) {
        for (int i = 0; i < ast->data.block.statement_count; i++) {
            collect_exports_from_node(analyzer, ast->data.block.statements[i]);
        }
    } else {
        collect_exports_from_node(analyzer, ast);
    }
    if (analyzer->error_report) {
        analyzer->error_report_baseline_errors = analyzer->error_report->error_count;
        analyzer->error_report_baseline_warnings = analyzer->error_report->warning_count;
        analyzer->error_report_baseline_set = true;
    }
}

/* Single source of truth for the project root that owns a source file: walk
 * up to the nearest project.krt, otherwise fall back to the library root that
 * contains the file. */
static bool semantic_analyzer_project_root(const char* source_path, char* root, size_t root_size) {
    if (!source_path || !root || root_size == 0) {
        return false;
    }
    if (snprintf(root, root_size, "%s", source_path) >= (int)root_size) {
        return false;
    }
    char* file_name = strrchr(root, '/');
    if (!file_name) {
        snprintf(root, root_size, ".");
    } else if (file_name == root) {
        root[1] = '\0';
    } else {
        *file_name = '\0';
    }

    char search[PATH_MAX];
    snprintf(search, sizeof(search), "%s", root);
    bool found_project_manifest = false;
    for (;;) {
        char manifest[PATH_MAX];
        int manifest_length = snprintf(manifest, sizeof(manifest), "%s/project.krt", search);
        struct stat st;
        if (manifest_length >= 0 && (size_t)manifest_length < sizeof(manifest) && stat(manifest, &st) == 0 &&
            S_ISREG(st.st_mode)) {
            snprintf(root, root_size, "%s", search);
            found_project_manifest = true;
            break;
        }

        if (strcmp(search, "/") == 0) {
            break;
        }
        char* parent = strrchr(search, '/');
        if (!parent) {
            break;
        }
        if (parent == search) {
            search[1] = '\0';
        } else {
            *parent = '\0';
        }
    }

    /* Imported sources do not normally carry a project.krt of their own.  When
     * compiling such a source, retain the library root that contains it rather
     * than treating (for example) libs/System as a new project root. */
    if (!found_project_manifest) {
        char* library_component = NULL;
        for (char* component = strstr(root, "/libs/"); component != NULL; component = strstr(component + 1, "/libs/")) {
            library_component = component;
        }
        if (library_component) {
            *library_component = '\0';
        } else {
            size_t root_length = strlen(root);
            if (root_length >= 5 && strcmp(root + root_length - 5, "/libs") == 0) {
                if (root_length == 5) {
                    root[1] = '\0';
                } else {
                    root[root_length - 5] = '\0';
                }
            }
        }
    }
    return true;
}

static void semantic_analyzer_set_project_libs_path(SemanticAnalyzer* analyzer) {
    if (!analyzer || !analyzer->input_file_path) {
        return;
    }

    char project_root[PATH_MAX];
    if (!semantic_analyzer_project_root(analyzer->input_file_path, project_root, sizeof(project_root))) {
        KrtError("Source file path is too long: %s", analyzer->input_file_path);
        return;
    }

    char libs_path[PATH_MAX];
    int libs_length = strcmp(project_root, "/") == 0 ? snprintf(libs_path, sizeof(libs_path), "/libs")
                                                     : snprintf(libs_path, sizeof(libs_path), "%s/libs", project_root);
    if (libs_length >= 0 && (size_t)libs_length < sizeof(libs_path)) {
        analyzer->libs_path = KRT_STRDUP(libs_path);
        if (!analyzer->libs_path) {
            semantic_analyzer_add_error(analyzer, "Out of memory while recording library path");
        }
    }
}

static bool semantic_analyzer_set_input_path(SemanticAnalyzer* analyzer, const char* path) {
    analyzer->input_file_path = KRT_STRDUP(path);
    if (!analyzer->input_file_path) {
        semantic_analyzer_add_error(analyzer, "Out of memory while recording source file path");
        return false;
    }
    return true;
}

void semantic_analyzer_set_input_file(SemanticAnalyzer* analyzer, const char* file_path) {
    if (!analyzer) {
        return;
    }

    if (analyzer->input_file_path) {
        KRT_FREE(analyzer->input_file_path);
        analyzer->input_file_path = NULL;
    }

    if (analyzer->libs_path) {
        KRT_FREE(analyzer->libs_path);
        analyzer->libs_path = NULL;
    }

    if (file_path) {
        char abs_path[PATH_MAX];
#ifdef _WIN32
        const char* resolved = _fullpath(abs_path, file_path, sizeof(abs_path));
        if (!semantic_analyzer_set_input_path(analyzer, resolved ? resolved : file_path)) {
            return;
        }
        for (char* p = analyzer->input_file_path; p && *p; ++p) {
            if (*p == '\\') {
                *p = '/';
            }
        }
#else
        bool path_ok = false;
        if (file_path[0] == '/') {
            path_ok = semantic_analyzer_set_input_path(analyzer, file_path);
        } else if (realpath(file_path, abs_path) != NULL) {
            path_ok = semantic_analyzer_set_input_path(analyzer, abs_path);
        } else {
            KrtError("Unable to resolve source file path: %s", file_path);
            char cwd[PATH_MAX];
            if (getcwd(cwd, sizeof(cwd)) != NULL) {
                int length = snprintf(abs_path, sizeof(abs_path), "%s/%s", cwd, file_path);
                path_ok = semantic_analyzer_set_input_path(
                    analyzer, length >= 0 && (size_t)length < sizeof(abs_path) ? abs_path : file_path);
            } else {
                path_ok = semantic_analyzer_set_input_path(analyzer, file_path);
            }
        }
        if (!path_ok) {
            return;
        }
#endif

        semantic_analyzer_set_project_libs_path(analyzer);
    }
}

bool semantic_analyzer_push_class_context(SemanticAnalyzer* analyzer, const char* class_name) {
    if (!analyzer || !class_name) {
        return false;
    }

    if (analyzer->class_stack_size >= analyzer->class_stack_capacity) {
        if (!krt_capacity_can_grow(analyzer->class_stack_capacity, sizeof(*analyzer->class_name_stack))) {
            KrtError("Class context stack capacity overflow");
            return false;
        }
        int new_capacity = analyzer->class_stack_capacity * 2;
        char** new_stack = (char**)KRT_REALLOC(analyzer->class_name_stack, sizeof(char*) * (size_t)new_capacity);
        if (!new_stack) {
            KrtError("Failed to allocate class context stack");
            return false;
        }
        analyzer->class_name_stack = new_stack;
        analyzer->class_stack_capacity = new_capacity;
    }

    char* copy = KRT_STRDUP(class_name);
    if (!copy) {
        KrtError("Failed to allocate class context name");
        return false;
    }
    analyzer->class_name_stack[analyzer->class_stack_size++] = copy;
    return true;
}

void semantic_analyzer_pop_class_context(SemanticAnalyzer* analyzer) {
    if (!analyzer || analyzer->class_stack_size <= 0) {
        return;
    }

    analyzer->class_stack_size--;
    KRT_FREE(analyzer->class_name_stack[analyzer->class_stack_size]);
    analyzer->class_name_stack[analyzer->class_stack_size] = NULL;
}

static void semantic_analyzer_add_using_directive(SemanticAnalyzer* analyzer, ASTNode* using_node) {
    if (!analyzer || !using_node) {
        return;
    }
    const char* using_alias = using_node->data.using_directive.alias;
    char** using_path = using_node->data.using_directive.namespace_path;
    int using_path_length = using_node->data.using_directive.path_length;
    if (using_path_length < 0 || (using_path_length > 0 && !using_path)) {
        semantic_analyzer_add_error_at(analyzer, using_node, "Using directive is missing its namespace path");
        return;
    }
    for (int j = 0; j < using_path_length; j++) {
        if (!using_path[j]) {
            semantic_analyzer_add_error_at(analyzer, using_node, "Using directive has an empty namespace part");
            return;
        }
    }
    for (int i = 0; i < analyzer->using_count; i++) {
        UsingDirective* existing = analyzer->using_directives[i];
        if (existing->is_alias != using_node->data.using_directive.is_alias ||
            existing->path_length != using_path_length) {
            continue;
        }
        if ((existing->alias == NULL) != (using_alias == NULL) ||
            (using_alias && strcmp(existing->alias, using_alias) != 0)) {
            continue;
        }
        if (existing->path_length > 0 && !existing->namespace_path) {
            continue;
        }
        bool same_path = true;
        for (int j = 0; j < existing->path_length; j++) {
            if (!existing->namespace_path[j] || strcmp(existing->namespace_path[j], using_path[j]) != 0) {
                same_path = false;
                break;
            }
        }
        if (same_path) {
            return;
        }
    }
    if (analyzer->using_count >= analyzer->using_capacity) {
        if (analyzer->using_capacity > INT_MAX / 2) {
            semantic_analyzer_add_error_at(analyzer, using_node, "Too many using directives");
            return;
        }
        int capacity = analyzer->using_capacity * 2;
        UsingDirective** directives = KRT_REALLOC(analyzer->using_directives, (size_t)capacity * sizeof(*directives));
        if (!directives) {
            semantic_analyzer_add_error_at(analyzer, using_node, "Out of memory while collecting using directives");
            return;
        }
        analyzer->using_directives = directives;
        analyzer->using_capacity = capacity;
    }
    UsingDirective* directive = KRT_CALLOC(1, sizeof(*directive));
    if (!directive) {
        semantic_analyzer_add_error_at(analyzer, using_node, "Out of memory while collecting using directive");
        return;
    }
    if (using_alias) {
        directive->alias = KRT_STRDUP(using_alias);
        if (!directive->alias) {
            goto allocation_failed;
        }
    }
    directive->is_alias = using_node->data.using_directive.is_alias;
    directive->path_length = using_path_length;
    if (using_path_length > 0) {
        directive->namespace_path = KRT_CALLOC(directive->path_length, sizeof(*directive->namespace_path));
        if (!directive->namespace_path) {
            goto allocation_failed;
        }
        for (int i = 0; i < directive->path_length; i++) {
            directive->namespace_path[i] = KRT_STRDUP(using_path[i]);
            if (!directive->namespace_path[i]) {
                goto allocation_failed;
            }
        }
    }
    analyzer->using_directives[analyzer->using_count++] = directive;
    return;

allocation_failed:
    if (directive->namespace_path) {
        for (int i = 0; i < directive->path_length; i++) {
            KRT_FREE(directive->namespace_path[i]);
        }
        KRT_FREE(directive->namespace_path);
    }
    KRT_FREE(directive->alias);
    KRT_FREE(directive);
    semantic_analyzer_add_error_at(analyzer, using_node, "Out of memory while copying using directive");
}

static SymbolEntry* semantic_analyzer_lookup_namespace(SemanticAnalyzer* analyzer, char** namespace_path,
                                                       int path_length) {
    if (!analyzer || !namespace_path || path_length <= 0) {
        return NULL;
    }

    SymbolEntry* current = NULL;

    SymbolTable* current_table = analyzer->global_symbol_table ? analyzer->global_symbol_table : analyzer->symbol_table;

    for (int i = 0; i < path_length; i++) {
        if (!namespace_path[i]) {
            return NULL;
        }
        current = symbol_table_lookup(current_table, namespace_path[i]);

        if (!current) {
            return NULL;
        }

        if (i < path_length - 1) {
            if (current->type != SYMBOL_NAMESPACE) {
                return NULL;
            }
            if (!current->nested_table) {
                return NULL;
            }

            current_table = current->nested_table;
        }
    }

    if (current && current->type != SYMBOL_NAMESPACE) {
        return NULL;
    }

    return current;
}

#include "SemanticAliases.inc"

static SymbolEntry* semantic_analyzer_lookup_with_usings(SemanticAnalyzer* analyzer, const char* name) {
    if (!analyzer || !name) {
        return NULL;
    }

    SymbolEntry* result = symbol_table_lookup_scope_chain(analyzer->symbol_table, name);
    if (result) {
        return result;
    }
    result = semantic_lookup_alias_symbol(analyzer, name);
    if (result) {
        return result;
    }

    for (int i = 0; i < analyzer->using_count; i++) {
        UsingDirective* directive = analyzer->using_directives[i];
        if (!directive || directive->path_length <= 0 || directive->is_alias) {
            continue;
        }

        SymbolEntry* ns =
            semantic_analyzer_lookup_namespace(analyzer, directive->namespace_path, directive->path_length);
        if (ns && ns->nested_table) {
            SymbolEntry* found = symbol_table_lookup(ns->nested_table, name);
            if (found) {
                if (result && found != result) {
                    semantic_analyzer_add_error(analyzer, "Ambiguous name '%s' imported by multiple using directives",
                                                name);
                    return NULL;
                }
                result = found;
            }
        }
    }

    return result;
}

const char* semantic_analyzer_get_current_class_context(SemanticAnalyzer* analyzer) {
    if (!analyzer || analyzer->class_stack_size <= 0) {
        return NULL;
    }
    return analyzer->class_name_stack[analyzer->class_stack_size - 1];
}

static bool semantic_class_has_members(SymbolEntry* cls) {
    if (!cls || !cls->nested_table) {
        return false;
    }
    SymbolTable* nt = cls->nested_table;
    for (SymbolScope* sc = nt->current_scope; sc; sc = sc->parent) {
        if (sc->symbols) {
            return true;
        }
    }
    if (nt->hash_table) {
        for (int b = 0; b < nt->hash_size; b++) {
            if (nt->hash_table[b]) {
                return true;
            }
        }
    }
    return false;
}

static SymbolEntry* semantic_lookup_method_by_arity(SemanticAnalyzer* analyzer, SymbolTable* nested,
                                                    const char* class_name, const char* method_name, int argc,
                                                    ASTNode* const* args);
static SymbolEntry* semantic_lookup_method_in_global_class(SemanticAnalyzer* analyzer, const char* class_name,
                                                           const char* method_name, int argc, ASTNode* const* args) {
    if (!analyzer || !analyzer->global_symbol_table || !class_name || !method_name) {
        return NULL;
    }
    SymbolEntry* gcls = symbol_table_lookup(analyzer->global_symbol_table, class_name);
    if (!gcls || gcls->type != SYMBOL_CLASS || !gcls->nested_table) {
        return NULL;
    }
    return semantic_lookup_method_by_arity(analyzer, gcls->nested_table, class_name, method_name, argc, args);
}

static SymbolEntry* semantic_analyzer_lookup_class(SemanticAnalyzer* analyzer, const char* class_name) {
    if (!analyzer || !class_name) {
        return NULL;
    }

    /* A class is only usable once it owns a scope; a bare declaration is not
     * a definition and must not be handed to callers as one. */
    SymbolEntry* fallback = NULL;
    SymbolTable* table = analyzer->symbol_table;
    while (table) {
        SymbolEntry* result = symbol_table_lookup(table, class_name);
        if (result && result->type == SYMBOL_CLASS) {
            if (semantic_class_has_members(result)) {
                return result;
            }
            if (!fallback && result->nested_table) {
                fallback = result;
            }
        }
        table = table->parent_table;
    }

    if (analyzer->global_symbol_table && analyzer->global_symbol_table != analyzer->symbol_table) {
        SymbolEntry* result = symbol_table_lookup(analyzer->global_symbol_table, class_name);
        if (result && result->type == SYMBOL_CLASS) {
            if (semantic_class_has_members(result)) {
                return result;
            }
            if (!fallback && result->nested_table) {
                fallback = result;
            }
        }
    }

    if (!fallback) {
        SymbolEntry* alias = semantic_lookup_alias_symbol(analyzer, class_name);
        if (alias && alias->type == SYMBOL_CLASS) {
            return alias;
        }
    }

    return fallback;
}

/* Single source of truth for the type of `c ? a : b`. */
static KrtTokenType semantic_ternary_result_type(KrtTokenType left, KrtTokenType right) {
    if (left == TOKEN_UNKNOWN || right == TOKEN_UNKNOWN) {
        return TOKEN_UNKNOWN;
    }
    if (left == right) {
        return left;
    }
    if ((left == TOKEN_STRING && right == TOKEN_NULL) || (right == TOKEN_STRING && left == TOKEN_NULL)) {
        return TOKEN_STRING;
    }
    if (left == TOKEN_FLOAT64 || right == TOKEN_FLOAT64) {
        return TOKEN_FLOAT64;
    }
    if (left == TOKEN_FLOAT32 || right == TOKEN_FLOAT32) {
        return TOKEN_FLOAT32;
    }
    return KrtTokenIntegerCommon(left, right);
}

/* Element type of an array expression.  TOKEN_EOF is the "not an array, or
 * element type unknown" sentinel; callers must treat it as "no stride"
 * rather than as a byte count. */
static KrtTokenType semantic_array_element_type_depth(SemanticAnalyzer* analyzer, ASTNode* expr, int depth) {
    if (!expr) {
        return TOKEN_EOF;
    }
    if (depth > 64) {
        return TOKEN_EOF;
    }
    if (!KrtSourceIsPointer(expr->resolved_type) && expr->resolved_type.is_array) {
        return expr->resolved_type.token;
    }
    if (expr->type == AST_IDENTIFIER) {
        SymbolEntry* symbol = symbol_table_lookup_scope_chain(analyzer->symbol_table, expr->data.identifier_name);
        return symbol && symbol->is_array ? symbol->value_type : TOKEN_EOF;
    }
    if (expr->type == AST_NEW_ARRAY_EXPRESSION) {
        return expr->data.new_array_expr.type_token;
    }
    if (KrtAstIsArrayView(expr)) {
        return expr->data.cast_expr.target_type;
    }
    if (expr->type == AST_ARRAY_LITERAL && !KrtSourceIsPointer(expr->resolved_type)) {
        return expr->resolved_type.token;
    }
    if (expr->type == AST_MEMBER_ACCESS && expr->data.member_access.resolved_is_array) {
        return expr->resolved_type.token;
    }
    if (expr->type == AST_TERNARY_OPERATION) {
        if (expr->data.ternary_op.true_value->type == AST_NULL) {
            return semantic_array_element_type_depth(analyzer, expr->data.ternary_op.false_value, depth + 1);
        }
        if (expr->data.ternary_op.false_value->type == AST_NULL) {
            return semantic_array_element_type_depth(analyzer, expr->data.ternary_op.true_value, depth + 1);
        }
        KrtTokenType left = semantic_array_element_type_depth(analyzer, expr->data.ternary_op.true_value, depth + 1);
        KrtTokenType right = semantic_array_element_type_depth(analyzer, expr->data.ternary_op.false_value, depth + 1);
        if (left == TOKEN_EOF || right == TOKEN_EOF) {
            return TOKEN_EOF;
        }
        KrtTokenType merged = semantic_ternary_result_type(left, right);
        return merged == TOKEN_UNKNOWN ? TOKEN_EOF : merged;
    }
    return TOKEN_EOF;
}

static KrtTokenType semantic_array_element_type(SemanticAnalyzer* analyzer, ASTNode* expr) {
    return semantic_array_element_type_depth(analyzer, expr, 0);
}

static bool semantic_is_array_value(SemanticAnalyzer* analyzer, ASTNode* expr) {
    return expr && (expr->type == AST_ARRAY_LITERAL || semantic_array_element_type(analyzer, expr) != TOKEN_EOF);
}

static int semantic_tuple_arity(SemanticAnalyzer* analyzer, ASTNode* expr) {
    if (expr->type == AST_TUPLE_EXPRESSION) {
        return expr->data.tuple_expr.element_count;
    }
    if (expr->type == AST_IDENTIFIER) {
        SymbolEntry* symbol = symbol_table_lookup_scope_chain(analyzer->symbol_table, expr->data.identifier_name);
        return symbol ? symbol->tuple_arity : 0;
    }
    return 0;
}

static KrtTokenType semantic_analyzer_infer_expression_type(SemanticAnalyzer* analyzer, ASTNode* expr) {
    if (!expr) {
        return TOKEN_UNKNOWN;
    }
    /* Array overloads are named by their element token, while the ABI passes an address. */
    KrtTokenType element_type = semantic_array_element_type(analyzer, expr);
    if (element_type != TOKEN_EOF) {
        return element_type;
    }
    if (expr->resolved_type.token) {
        return KrtSourceStorage(expr->resolved_type);
    }

    switch (expr->type) {
    case AST_NUMBER: {
        if (!expr->is_integer_literal) {
            return expr->declared_type.token == TOKEN_FLOAT32 ? TOKEN_FLOAT32 : TOKEN_FLOAT64;
        }
        if (expr->integer_value <= INT32_MAX) {
            return TOKEN_INT32;
        }
        if (expr->integer_value <= INT64_MAX) {
            return TOKEN_INT64;
        }
        if (expr->integer_value <= KrtIntegerMask(127)) {
            return TOKEN_INT128;
        }
        return TOKEN_UINT128;
    }
    case AST_STRING:
        return TOKEN_STRING;
    case AST_BOOLEAN:
        return TOKEN_BOOL;
    case AST_CHAR_LITERAL:
        return TOKEN_CHAR;
    case AST_IDENTIFIER: {
        SymbolEntry* sym = symbol_table_lookup_scope_chain(analyzer->symbol_table, expr->data.identifier_name);
        if (sym && sym->value_type != TOKEN_EOF) {
            return sym->value_type;
        }
        return TOKEN_UNKNOWN;
    }
    case AST_CAST_EXPRESSION:
        return expr->data.cast_expr.target_type;
    case AST_CALL: {
        SymbolEntry* callee = NULL;
        if (expr->data.call.resolved_mangled_name) {
            callee = symbol_table_lookup_scope_chain(analyzer->symbol_table, expr->data.call.resolved_mangled_name);
        }
        if (!callee && expr->data.call.name) {
            callee = symbol_table_lookup_scope_chain(analyzer->symbol_table, expr->data.call.name);
            if (!callee && expr->data.call.resolved_class_name) {
                char* legacy = name_mangle_simple(expr->data.call.resolved_class_name, expr->data.call.name);
                if (legacy) {
                    callee = symbol_table_lookup_scope_chain(analyzer->symbol_table, legacy);
                    KRT_FREE(legacy);
                }
            }
        }
        if (callee && callee->value_type != TOKEN_EOF) {
            return callee->value_type;
        }
        return TOKEN_UNKNOWN;
    }
    case AST_UNARY_OPERATION: {
        if (expr->data.unary_op.operator == TOKEN_NOT) {
            return TOKEN_BOOL;
        }
        KrtTokenType operand = semantic_analyzer_infer_expression_type(analyzer, expr->data.unary_op.operand);
        return operand == TOKEN_UNKNOWN ? TOKEN_UNKNOWN : operand;
    }
    case AST_TERNARY_OPERATION: {
        KrtTokenType left = semantic_analyzer_infer_expression_type(analyzer, expr->data.ternary_op.true_value);
        KrtTokenType right = semantic_analyzer_infer_expression_type(analyzer, expr->data.ternary_op.false_value);
        return semantic_ternary_result_type(left, right);
    }
    case AST_BINARY_OPERATION: {
        KrtTokenType op = expr->data.binary_op.operator;
        if (op == TOKEN_EQUAL || op == TOKEN_NOT_EQUAL || op == TOKEN_LESS || op == TOKEN_GREATER ||
            op == TOKEN_LESS_EQUAL || op == TOKEN_GREATER_EQUAL || op == TOKEN_AND || op == TOKEN_OR) {
            return TOKEN_BOOL;
        }
        KrtTokenType left = semantic_analyzer_infer_expression_type(analyzer, expr->data.binary_op.left);
        KrtTokenType right = semantic_analyzer_infer_expression_type(analyzer, expr->data.binary_op.right);
        if (left == TOKEN_UNKNOWN || right == TOKEN_UNKNOWN) {
            return TOKEN_UNKNOWN;
        }
        if (op == TOKEN_ASSIGN) {
            return left;
        }
        if (left == TOKEN_FLOAT64 || right == TOKEN_FLOAT64) {
            return TOKEN_FLOAT64;
        }
        if (left == TOKEN_FLOAT32 || right == TOKEN_FLOAT32) {
            return TOKEN_FLOAT32;
        }
        if (left == TOKEN_STRING || right == TOKEN_STRING) {
            /* Only string + string is a valid operation; anything else is
             * diagnosed by the expression analyser. */
            return (op == TOKEN_PLUS && left == TOKEN_STRING && right == TOKEN_STRING) ? TOKEN_STRING : TOKEN_UNKNOWN;
        }
        if (op == TOKEN_LSHIFT || op == TOKEN_RSHIFT) {
            return left;
        }
        return KrtTokenIntegerCommon(left, right);
    }
    default:
        return TOKEN_UNKNOWN;
    }
}

/* Replace *slot with a copy of text, releasing the previous value.
 * Returns false when the copy could not be allocated. */
static bool semantic_set_resolved_name(char** slot, const char* text) {
    if (!text) {
        return true;
    }
    char* copy = KRT_STRDUP(text);
    if (!copy) {
        return false;
    }
    KRT_FREE(*slot);
    *slot = copy;
    return true;
}

void semantic_analyzer_add_error(SemanticAnalyzer* analyzer, const char* format, ...) {
    char message[1024];
    va_list args;
    va_start(args, format);
    int written = vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    if (written < 0) {
        message[0] = '\0';
    }
    semantic_analyzer_add_error_ex(analyzer, 0, 0, message, NULL);
}

void semantic_analyzer_add_error_ex(SemanticAnalyzer* analyzer, int line, int column, const char* message,
                                    const char* hint) {
    if (!analyzer) {
        // 9-11: never swallow a diagnostic just because the analyzer is gone.
        if (message) {
            KrtError("%s", message);
        }
        return;
    }

    analyzer->error_count++;

    if (analyzer->error_report) {
        KrtErrorReportAdd(analyzer->error_report, KRT_ERROR_ERROR, KRT_ERROR_STAGE_SEMANTIC, line, column, message,
                          hint ? hint : "");
        return;
    }

    if (line > 0) {
        KrtError_LOC(analyzer->input_file_path ? analyzer->input_file_path : "<input>", line, "%s", message);
    } else {
        KrtError("%s", message);
    }
}

void semantic_analyzer_add_error_at(SemanticAnalyzer* analyzer, ASTNode* node, const char* format, ...) {
    if (!analyzer) {
        return;
    }

    analyzer->error_count++;

    char message[512];
    va_list args;
    va_start(args, format);
    int written = vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    if (written < 0) {
        snprintf(message, sizeof(message), "%s", "internal error while formatting a diagnostic");
    }

    int line = node ? node->line : 0;
    int column = node ? node->col : 0;

    if (analyzer->error_report) {
        KrtErrorReportAdd(analyzer->error_report, KRT_ERROR_ERROR, KRT_ERROR_STAGE_SEMANTIC, line, column, message, "");
    } else {
        if (line > 0) {
            KrtError_LOC(analyzer->input_file_path ? analyzer->input_file_path : "<input>", line, "%s", message);
        } else {
            KrtError("%s", message);
        }
    }
}

void semantic_analyzer_add_warning(SemanticAnalyzer* analyzer, const char* format, ...) {
    if (!analyzer) {
        return;
    }

    analyzer->warning_count++;

    va_list args;
    va_start(args, format);

    char buffer[1024];
    vsnprintf(buffer, sizeof(buffer), format, args);

    if (analyzer->error_report) {
        KrtErrorReportAdd(analyzer->error_report, KRT_ERROR_WARNING, KRT_ERROR_STAGE_SEMANTIC, 0, 0, buffer, "");
    } else {
        KRT_WARNING("%s", buffer);
    }

    va_end(args);
}

static SymbolEntry* semantic_lookup_exact_in_class(SymbolTable* nested, const char* name) {
    return KrtSymbolTableLookupMember(nested, name);
}

static bool semantic_check_assignable(SemanticAnalyzer* analyzer, ASTNode* node, const char* name,
                                      SymbolEntry* symbol) {
    if (!symbol) {
        return true;
    }
    if (symbol->is_const) {
        semantic_analyzer_add_error_at(analyzer, node, "Cannot assign to constant: %s", name);
        return false;
    }
    if (symbol->type != SYMBOL_VARIABLE && symbol->type != SYMBOL_FIELD && symbol->type != SYMBOL_STATIC_FIELD) {
        semantic_analyzer_add_error_at(analyzer, node, "'%s' is not an assignable variable", name);
        return false;
    }
    return true;
}

static bool semantic_check_write_target(SemanticAnalyzer* analyzer, ASTNode* target) {
    if (target->type == AST_IDENTIFIER) {
        const char* name = target->data.identifier_name;
        return semantic_check_assignable(analyzer, target, name,
                                         symbol_table_lookup_scope_chain(analyzer->symbol_table, name));
    }
    if (target->type != AST_MEMBER_ACCESS) {
        return true;
    }
    const char* name = target->data.member_access.member_name;
    if (target->data.member_access.resolved_builtin_member != KRT_BUILTIN_MEMBER_NONE) {
        semantic_analyzer_add_error_at(analyzer, target, "Cannot assign to read-only member '%s'", name);
        return false;
    }
    SymbolEntry* owner = semantic_analyzer_lookup_class(analyzer, target->data.member_access.resolved_class_name);
    const char* mangled = target->data.member_access.resolved_mangled_name;
    SymbolEntry* member = owner ? semantic_lookup_exact_in_class(owner->nested_table, mangled) : NULL;
    if (!member && owner) {
        member = semantic_lookup_exact_in_class(owner->nested_table, name);
    }
    return semantic_check_assignable(analyzer, target, name, member);
}

/* Compare magnitudes before normalization. In particular, -2^127 must
 * never be negated in a signed host integer. Casts explicitly request wrapping. */
static bool semantic_check_integer_initializer(SemanticAnalyzer* analyzer, ASTNode* value, KrtSourceType type) {
    int bits = KrtTokenIntegerBits(type.token);
    if (!bits || KrtSourceIsPointer(type)) {
        return true;
    }
    bool negative = false;
    while (value->type == AST_UNARY_OPERATION &&
           (value->data.unary_op.operator == TOKEN_MINUS || value->data.unary_op.operator == TOKEN_PLUS)) {
        negative ^= value->data.unary_op.operator == TOKEN_MINUS;
        value = value->data.unary_op.operand;
    }
    if (value->type != AST_NUMBER || !value->is_integer_literal) {
        return true;
    }
    KrtUInt128 magnitude = value->integer_value;
    /* Expanded enum constants already have a signed int32 representation. */
    if (value->declared_type.token == TOKEN_INT32 && value->data.number_value < 0) {
        negative = !negative;
        magnitude = -magnitude;
    }
    KrtUInt128 limit = KrtIntegerMask(bits);
    if (!KrtTokenIsUnsigned(type.token)) {
        limit = (limit >> 1) + negative;
    } else if (negative) {
        limit = 0;
    }
    if (magnitude > limit) {
        semantic_analyzer_add_error_at(analyzer, value, "Integer literal is outside the range of the declared type");
        return false;
    }
    return true;
}

#include "PointerAnalysis.inc"

/*
 * C#-style condition: only bool is accepted.  Without this, `if (5)` and
 * `while ("x")` compile silently and the run-time test is just "non-zero".
 */
static bool semantic_require_bool_condition(SemanticAnalyzer* analyzer, ASTNode* node, ASTNode* cond) {
    if (!cond) {
        return true;
    }
    KrtTokenType type = semantic_analyzer_infer_expression_type(analyzer, cond);
    if (type != TOKEN_BOOL && type != TOKEN_EOF && type != TOKEN_NULL && type != TOKEN_UNKNOWN) {
        semantic_analyzer_add_error_at(analyzer, node, "Condition must be of type bool (got token %d)", (int)type);
        return false;
    }
    return true;
}

/* --- lambda capture analysis ------------------------------------------- */

typedef struct {
    KrtArena* arena;
    char** names;
    int count;
    int capacity;
} SemanticNameList;

static void semantic_name_list_add(SemanticNameList* list, const char* name) {
    if (!name) {
        return;
    }
    for (int i = 0; i < list->count; i++) {
        if (strcmp(list->names[i], name) == 0) {
            return;
        }
    }
    if (list->count == list->capacity) {
        if (list->capacity > INT_MAX / 2 || !krt_capacity_can_grow(list->capacity, sizeof(*list->names))) {
            KRT_COMPILE_ERROR("Too many lambda bindings");
        }
        int capacity = list->capacity ? list->capacity * 2 : 8;
        char** names = KrtArenaRealloc(list->arena, list->names, (size_t)list->capacity * sizeof(*names),
                                       (size_t)capacity * sizeof(*names));
        if (!names) {
            KRT_COMPILE_ERROR("Out of memory recording lambda bindings");
        }
        list->names = names;
        list->capacity = capacity;
    }
    list->names[list->count++] = (char*)name;
}

static bool semantic_name_list_contains(SemanticNameList* list, const char* name) {
    if (!name) {
        return false;
    }
    for (int i = 0; i < list->count; i++) {
        if (strcmp(list->names[i], name) == 0) {
            return true;
        }
    }
    return false;
}

static bool semantic_lambda_decl_visitor(ASTNode* node, void* data) {
    SemanticNameList* list = (SemanticNameList*)data;
    if (node->type == AST_VARIABLE_DECLARATION) {
        semantic_name_list_add(list, node->data.variable_decl.name);
    }
    return node->type != AST_LAMBDA_EXPRESSION;
}

typedef struct {
    SemanticAnalyzer* analyzer;
    SemanticNameList* own;
    SemanticNameList* captures;
} SemanticCaptureContext;

static void semantic_capture_name(SemanticCaptureContext* ctx, const char* name) {
    if (!name || semantic_name_list_contains(ctx->own, name)) {
        return;
    }
    SymbolEntry* symbol = symbol_table_lookup_scope_chain(ctx->analyzer->symbol_table, name);
    if (symbol && symbol->type == SYMBOL_VARIABLE) {
        semantic_name_list_add(ctx->captures, name);
    }
}

static bool semantic_lambda_ref_visitor(ASTNode* node, void* data) {
    SemanticCaptureContext* ctx = data;
    if (node->type == AST_IDENTIFIER) {
        semantic_capture_name(ctx, node->data.identifier_name);
    } else if (node->type == AST_CALL && node->is_indirect_call && !node->data.call.object) {
        semantic_capture_name(ctx, node->data.call.name);
    } else if (node->type == AST_LAMBDA_EXPRESSION) {
        for (int i = 0; i < node->data.lambda_expr.capture_count; i++) {
            semantic_capture_name(ctx, node->data.lambda_expr.captures[i]);
        }
        return false;
    }
    return true;
}

static SymbolEntry* semantic_instance_class(SemanticAnalyzer* analyzer, ASTNode* object) {
    const char* name = object->resolved_type.type_name;
    if (object->type == AST_IDENTIFIER) {
        SymbolEntry* variable = symbol_table_lookup_scope_chain(analyzer->symbol_table, object->data.identifier_name);
        if (variable && variable->type == SYMBOL_CLASS) {
            return NULL;
        }
        if (variable && variable->class_type_name) {
            name = variable->class_type_name;
        }
    }
    return name ? semantic_analyzer_lookup_class(analyzer, name) : NULL;
}

static bool semantic_member_visible(SemanticAnalyzer* analyzer, ASTNode* expr, const SymbolEntry* owner,
                                    const SymbolEntry* member, const char* name) {
    const char* current = semantic_analyzer_get_current_class_context(analyzer);
    bool private_access = member->access == TOKEN_PRIVATE && (!current || strcmp(current, owner->name));
    bool protected_access =
        member->access == TOKEN_PROTECTED && !semantic_class_derives_from(analyzer, current, owner->name);
    if (private_access || protected_access) {
        semantic_analyzer_add_error_at(analyzer, expr, "Cannot access %s member '%s' of %s",
                                       private_access ? "private" : "protected", name, owner->name);
        return false;
    }
    return true;
}

static SymbolEntry* semantic_find_field(SemanticAnalyzer* analyzer, SymbolEntry** owner, const char* name) {
    for (int depth = 0; *owner && depth < 64; depth++) {
        SymbolEntry* field = KrtSymbolTableLookupMember((*owner)->nested_table, name);
        if (field && field->type == SYMBOL_FIELD) {
            return field;
        }
        if (!(*owner)->base_class_name) {
            break;
        }
        *owner = semantic_analyzer_lookup_class(analyzer, (*owner)->base_class_name);
    }
    return NULL;
}

static SymbolEntry* semantic_lookup_value(SemanticAnalyzer* analyzer, ASTNode* expr, const char* name) {
    SymbolEntry* entry = symbol_table_lookup_scope_chain(analyzer->symbol_table, name);
    if (!entry) {
        const char* current = semantic_analyzer_get_current_class_context(analyzer);
        SymbolEntry* owner = semantic_analyzer_lookup_class(analyzer, current);
        entry = semantic_find_field(analyzer, &owner, name);
        if (entry && !semantic_member_visible(analyzer, expr, owner, entry, name)) {
            return NULL;
        }
    }
    expr->is_implicit_field = entry && entry->type == SYMBOL_FIELD;
    return entry;
}

static bool semantic_resolve_field(SemanticAnalyzer* analyzer, ASTNode* expr, SymbolEntry* owner, SymbolEntry* field) {
    if (!semantic_member_visible(analyzer, expr, owner, field, field->name)) {
        return false;
    }
    expr->resolved_type = field->source_type;
    if (!expr->resolved_type.token) {
        expr->resolved_type.token = field->value_type;
    }
    if (expr->type == AST_NULL_CONDITIONAL) {
        expr->data.null_conditional.expression->resolved_type.type_name = owner->name;
        expr->data.null_conditional.resolved_is_array = field->is_array;
    } else {
        if (!semantic_set_resolved_name(&expr->data.member_access.resolved_class_name, owner->name)) {
            semantic_analyzer_add_error(analyzer, "Out of memory while resolving a member name");
            return false;
        }
        expr->data.member_access.resolved_is_array = field->is_array;
    }
    return true;
}

static bool semantic_class_has_explicit_constructor(const SymbolEntry* class_symbol, const char* class_name) {
    if (!class_symbol || !class_name || !class_symbol->class_declaration ||
        class_symbol->class_declaration->type != AST_CLASS_DECLARATION) {
        return false;
    }
    ASTNode* body = class_symbol->class_declaration->data.class_decl.body;
    if (!body) {
        return false;
    }
    const char* simple_name = strrchr(class_name, '.');
    simple_name = simple_name ? simple_name + 1 : class_name;
    int member_count = body->type == AST_BLOCK ? body->data.block.statement_count : 1;
    for (int i = 0; i < member_count; i++) {
        ASTNode* member = body->type == AST_BLOCK ? body->data.block.statements[i] : body;
        if (member && member->type == AST_ACCESS_MODIFIER) {
            member = member->data.access_modifier.member;
        }
        if (!member) {
            continue;
        }
        if (member->type == AST_CONSTRUCTOR_DECLARATION ||
            (member->type == AST_FUNCTION_DECLARATION && member->data.function_decl.name &&
             strcmp(member->data.function_decl.name, simple_name) == 0)) {
            return true;
        }
    }
    return false;
}

static bool semantic_analyze_new_expression(SemanticAnalyzer* analyzer, ASTNode* expr) {
    if (!expr || !expr->data.new_expr.class_name) {
        semantic_analyzer_add_error(analyzer, "Invalid new expression node");
        return false;
    }
    KrtTokenType type_token = expr->data.new_expr.type_token;
    const char* class_name = expr->data.new_expr.class_name;
    if (type_token == TOKEN_INT32) {
        if (expr->data.new_expr.argument_count > 0 && !expr->data.new_expr.arguments) {
            semantic_analyzer_add_error_at(analyzer, expr, "New expression is missing its arguments");
            return false;
        }
        for (int i = 0; i < expr->data.new_expr.argument_count; i++) {
            if (!expr->data.new_expr.arguments[i]) {
                semantic_analyzer_add_error_at(analyzer, expr, "New expression argument is missing");
                return false;
            }
            if (!semantic_analyzer_analyze_expression(analyzer, expr->data.new_expr.arguments[i])) {
                return false;
            }
        }
        return true;
    }
    if (!class_name || strlen(class_name) == 0) {
        semantic_analyzer_add_error(analyzer, "Invalid class name for new expression");
        return false;
    }
    SymbolEntry* class_symbol = semantic_analyzer_lookup_with_usings(analyzer, class_name);
    /* Legacy throw expressions may use the project's System.Exception
     * without a using directive. A source declaration takes precedence. */
    if (!class_symbol && !strcmp(class_name, "Exception") && analyzer->libs_path) {
        char path[PATH_MAX];
        int length = snprintf(path, sizeof(path), "%s/System/Exception.krt", analyzer->libs_path);
        if (length > 0 && (size_t)length < sizeof(path) && access(path, F_OK) == 0) {
            if (!import_krt_file(analyzer, path)) {
                return false;
            }
            class_symbol = semantic_analyzer_lookup_class(analyzer, class_name);
        }
    }
    if (!class_symbol) {
        semantic_analyzer_add_error(analyzer, "Undefined class: %s", class_name);
        return false;
    }
    if (class_symbol->type != SYMBOL_CLASS) {
        semantic_analyzer_add_error(analyzer, "%s is not a class", class_name);
        return false;
    }
    int argument_count = expr->data.new_expr.argument_count;
    if (argument_count > 0 && !expr->data.new_expr.arguments) {
        semantic_analyzer_add_error_at(analyzer, expr, "New expression is missing its arguments");
        return false;
    }
    for (int i = 0; i < argument_count; i++) {
        if (!expr->data.new_expr.arguments[i] ||
            !semantic_analyzer_analyze_expression(analyzer, expr->data.new_expr.arguments[i])) {
            return false;
        }
    }
    SymbolEntry* constructor = semantic_lookup_method_by_arity(
        analyzer, class_symbol->nested_table, class_name, class_name, argument_count, expr->data.new_expr.arguments);
    if (!constructor && class_symbol->nested_table) {
        char* ctor_key = name_mangle_constructor(class_name, argument_count);
        if (ctor_key) {
            constructor = symbol_table_lookup(class_symbol->nested_table, ctor_key);
            KRT_FREE(ctor_key);
        }
    }
    bool has_explicit_constructor = semantic_class_has_explicit_constructor(class_symbol, class_name);
    if (constructor && constructor->source_type.function) {
        expr->function_type = constructor->source_type.function;
        if (expr->function_type->parameter_count != argument_count) {
            semantic_analyzer_add_error_at(analyzer, expr, "Constructor for '%s' expects %d argument(s), got %d",
                                           class_name, expr->function_type->parameter_count, argument_count);
            return false;
        }
        for (int i = 0; i < argument_count; i++) {
            if (!call_argument_assignable(analyzer, expr->data.new_expr.arguments[i],
                                          expr->function_type->parameters[i])) {
                return false;
            }
        }
    } else if (has_explicit_constructor || argument_count > 0) {
        semantic_analyzer_add_error_at(analyzer, expr, "Class '%s' has no constructor accepting %d argument(s)",
                                       class_name, argument_count);
        return false;
    }
    return true;
}

static bool semantic_analyze_member_access(SemanticAnalyzer* analyzer, ASTNode* expr) {
    bool object_ok = semantic_analyzer_analyze_expression(analyzer, expr->data.member_access.object);
    if (!object_ok) {
        return false;
    }

    ASTNode* object = expr->data.member_access.object;
    const char* member_name = expr->data.member_access.member_name;

    if (object) {
        SymbolEntry* owner = semantic_instance_class(analyzer, object);
        SymbolEntry* field = semantic_find_field(analyzer, &owner, member_name);
        if (field) {
            return semantic_resolve_field(analyzer, expr, owner, field);
        }
    }

    if (object && (object->type == AST_THIS || object->type == AST_BASE ||
                   (object->type == AST_IDENTIFIER && strcmp(object->data.identifier_name, "this") == 0))) {
        const char* current_class = semantic_analyzer_get_current_class_context(analyzer);
        if (current_class) {
            SymbolEntry* member = symbol_table_lookup_scope_chain(analyzer->symbol_table, member_name);
            if (member && member->type == SYMBOL_STATIC_FIELD) {
                semantic_analyzer_add_error_at(analyzer, expr,
                                               "Cannot access static member '%s' through 'this'; use '%s.%s' instead",
                                               member_name, current_class, member_name);
                return false;
            }
            if (member &&
                (member->type == SYMBOL_FIELD || member->type == SYMBOL_FUNCTION || member->type == SYMBOL_VARIABLE)) {
                if (!semantic_set_resolved_name(&expr->data.member_access.resolved_class_name, current_class)) {
                    semantic_analyzer_add_error(analyzer, "Out of memory while resolving a member name");
                    return false;
                }
                expr->data.member_access.resolved_is_array = member->is_array;
                expr->resolved_type = member->source_type;
                if (!expr->resolved_type.token) {
                    expr->resolved_type.token = member->value_type;
                }
                return true;
            }
            semantic_analyzer_add_error(analyzer, "Undefined member '%s' in class '%s'", member_name, current_class);
            return false;
        }
    }

    if (object && object->type == AST_IDENTIFIER) {
        const char* class_name = object->data.identifier_name;
        SymbolEntry* class_symbol = semantic_analyzer_lookup_class(analyzer, class_name);
        if (class_symbol && class_symbol->type == SYMBOL_CLASS) {
            if (class_symbol->name) {
                class_name = class_symbol->name;
            }
            char* mangled_name = name_mangle_simple(class_name, member_name);
            SymbolEntry* member = NULL;
            if (class_symbol->nested_table && mangled_name) {
                member = symbol_table_lookup(class_symbol->nested_table, mangled_name);
            }
            if (!member && class_symbol->nested_table) {
                member = symbol_table_lookup(class_symbol->nested_table, member_name);
            }
            if (member && (member->type == SYMBOL_STATIC_FIELD || member->type == SYMBOL_FUNCTION)) {
                const char* from_class = semantic_analyzer_get_current_class_context(analyzer);
                if (member->access == TOKEN_PRIVATE &&
                    (!from_class || !class_name || strcmp(from_class, class_name) != 0)) {
                    semantic_analyzer_add_error_at(analyzer, expr, "Cannot access private member '%s' of %s",
                                                   member_name, class_name);
                    if (mangled_name) {
                        KRT_FREE(mangled_name);
                    }
                    return false;
                }
                if (!semantic_set_resolved_name(&expr->data.member_access.resolved_class_name, class_name)) {
                    if (mangled_name) {
                        KRT_FREE(mangled_name);
                    }
                    semantic_analyzer_add_error(analyzer, "Out of memory while resolving a member name");
                    return false;
                }
                if (expr->data.member_access.resolved_mangled_name) {
                    KRT_FREE(expr->data.member_access.resolved_mangled_name);
                }
                expr->data.member_access.resolved_mangled_name = mangled_name;
                expr->data.member_access.resolved_is_array = member->is_array;
                expr->resolved_type = member->source_type;
                if (!expr->resolved_type.token) {
                    expr->resolved_type.token = member->value_type;
                }
                return true;
            }
            if (mangled_name) {
                KRT_FREE(mangled_name);
            }
        }
    }

    /* Resolve built-in Length properties here, leaving code generation an
     * explicit semantic tag instead of inferring behavior from the name.
     * A user-declared member of that name always wins. */
    if (member_name && strcmp(member_name, "Length") == 0) {
        KrtTokenType element_type = semantic_array_element_type(analyzer, object);
        if (element_type != TOKEN_EOF) {
            expr->data.member_access.resolved_builtin_member = KRT_BUILTIN_MEMBER_ARRAY_LENGTH;
            expr->resolved_type = (KrtSourceType){.token = TOKEN_INT32};
            return true;
        }
        KrtTokenType object_type = semantic_analyzer_infer_expression_type(analyzer, object);
        if (object_type == TOKEN_TYPE_STRING || object_type == TOKEN_STRING) {
            expr->data.member_access.resolved_builtin_member = KRT_BUILTIN_MEMBER_STRING_LENGTH;
            expr->resolved_type = (KrtSourceType){.token = TOKEN_INT32};
            return true;
        }
    }

    /* Nothing above claimed this member: it does not exist.  Falling through
     * used to accept `(5).Length`, `null.Length` and unknown members. */
    semantic_analyzer_add_error_at(analyzer, expr, "Undefined member '%s'", member_name);
    return false;
}

static bool semantic_analyze_lambda(SemanticAnalyzer* analyzer, ASTNode* expr) {
    ASTNode* body = expr->data.lambda_expr.expression ? expr->data.lambda_expr.expression : expr->data.lambda_expr.body;
    if (!body) {
        semantic_analyzer_add_error_at(analyzer, expr, "Lambda has no body");
        return false;
    }
    int count = expr->data.lambda_expr.parameter_count;
    SemanticNameList own = {.arena = analyzer->type_arena};
    SemanticNameList captures = {.arena = analyzer->type_arena};
    if (!symbol_table_push_scope(analyzer->symbol_table)) {
        semantic_analyzer_add_error_at(analyzer, expr, "Out of memory while entering lambda scope");
        return false;
    }
    for (int i = 0; i < count; i++) {
        const char* name = expr->data.lambda_expr.parameters[i];
        SymbolEntry* param = name ? symbol_table_define(analyzer->symbol_table, name, SYMBOL_VARIABLE, 0, NULL) : NULL;
        if (!param) {
            semantic_analyzer_add_error_at(analyzer, expr, "Failed to define lambda parameter %d", i);
            symbol_table_pop_scope(analyzer->symbol_table);
            return false;
        }
        param->source_type = expr->data.lambda_expr.parameter_types[i];
        param->value_type = KrtSourceStorage(param->source_type);
        param->is_initialized = 1;
        semantic_name_list_add(&own, name);
    }
    analyzer->lambda_depth++;
    bool body_ok = expr->data.lambda_expr.expression ? semantic_analyzer_analyze_expression(analyzer, body)
                                                     : semantic_analyzer_analyze_statement(analyzer, body);
    analyzer->lambda_depth--;
    symbol_table_pop_scope(analyzer->symbol_table);
    if (!body_ok) {
        return false;
    }

    KrtAstVisit(body, semantic_lambda_decl_visitor, &own);
    SemanticCaptureContext capture_ctx = {analyzer, &own, &captures};
    KrtAstVisit(body, semantic_lambda_ref_visitor, &capture_ctx);
    KrtSourceType* types = NULL;
    if (captures.count) {
        types = KrtArenaAlloc(analyzer->type_arena, (size_t)captures.count * sizeof(*types));
        if (!types) {
            semantic_analyzer_add_error_at(analyzer, expr, "Out of memory recording lambda captures");
            return false;
        }
        for (int i = 0; i < captures.count; i++) {
            SymbolEntry* symbol = symbol_table_lookup_scope_chain(analyzer->symbol_table, captures.names[i]);
            types[i] = symbol->source_type;
        }
    }
    expr->data.lambda_expr.captures = captures.names;
    expr->data.lambda_expr.capture_types = types;
    expr->data.lambda_expr.capture_count = captures.count;

    KrtFunctionType* fn = KrtArenaAlloc(analyzer->type_arena, sizeof(*fn));
    if (!fn) {
        semantic_analyzer_add_error_at(analyzer, expr, "Out of memory recording lambda signature");
        return false;
    }
    fn->parameter_count = count;
    fn->parameters = expr->data.lambda_expr.parameter_types;
    fn->result = body->resolved_type;
    if (fn->result.token == TOKEN_UNKNOWN || fn->result.token == TOKEN_EOF) {
        fn->result = (KrtSourceType){.token = TOKEN_INT32};
    }
    expr->function_type = fn;
    expr->resolved_type = (KrtSourceType){.token = TOKEN_FN, .function = fn};
    return true;
}

static bool semantic_check_string_comparison(SemanticAnalyzer* analyzer, ASTNode* expr) {
    ASTNode* left = expr->data.binary_op.left;
    ASTNode* right = expr->data.binary_op.right;
    KrtTokenType op = expr->data.binary_op.operator;
    KrtTokenType lt = semantic_analyzer_infer_expression_type(analyzer, left);
    KrtTokenType rt = semantic_analyzer_infer_expression_type(analyzer, right);
    bool ls = lt == TOKEN_STRING || lt == TOKEN_TYPE_STRING;
    bool rs = rt == TOKEN_STRING || rt == TOKEN_TYPE_STRING;
    if (!ls && !rs) {
        return true;
    }
    bool ln = lt == TOKEN_NULL || left->type == AST_NULL;
    bool rn = rt == TOKEN_NULL || right->type == AST_NULL;
    bool equality = op == TOKEN_EQUAL || op == TOKEN_NOT_EQUAL;
    bool relational = op == TOKEN_LESS || op == TOKEN_GREATER || op == TOKEN_LESS_EQUAL || op == TOKEN_GREATER_EQUAL;
    if (relational) {
        semantic_analyzer_add_error_at(analyzer, expr, "String values only support equality comparisons");
        return false;
    }
    if (equality && !((ls && rs) || (ls && rn) || (rs && ln))) {
        semantic_analyzer_add_error_at(analyzer, expr,
                                       "String values only support equality comparisons with another string or null");
        return false;
    }
    return true;
}

static bool semantic_try_constant_int_ext(SemanticAnalyzer* analyzer, ASTNode* expr, long* result) {
    if (expr && expr->type == AST_SIZEOF_EXPRESSION && expr->data.sizeof_expr.size_resolved) {
        *result = expr->data.sizeof_expr.resolved_size;
        return true;
    }
    return semantic_try_constant_int(analyzer, expr, result);
}

static bool semantic_layout_type_size(SemanticAnalyzer* analyzer, KrtSourceType type, int depth, int* out_size,
                                      int* out_align);

static bool semantic_layout_struct_size(SemanticAnalyzer* analyzer, const ASTNode* decl, int depth, int* out_size,
                                        int* out_align) {
    if (!decl || decl->type != AST_CLASS_DECLARATION || depth > 64) {
        return false;
    }
    const ASTNode* body = decl->data.class_decl.body;
    if (!body || body->type != AST_BLOCK) {
        *out_size = 1;
        *out_align = 1;
        return true;
    }
    int offset = 0;
    int alignment = 1;
    for (int i = 0; i < body->data.block.statement_count; i++) {
        const ASTNode* member = body->data.block.statements[i];
        if (member && member->type == AST_ACCESS_MODIFIER) {
            member = member->data.access_modifier.member;
        }
        if (!member || member->type != AST_VARIABLE_DECLARATION) {
            continue;
        }
        KrtSourceType field_type = member->declared_type;
        if (!field_type.token) {
            field_type.token = member->data.variable_decl.type;
            field_type.pointer_depth = (unsigned)member->data.variable_decl.pointer_depth;
            field_type.type_name = member->data.variable_decl.template_instantiation_type;
            field_type.is_array = member->data.variable_decl.is_array != 0;
        }
        bool is_array = member->data.variable_decl.is_array || field_type.is_array;
        int field_size = 0;
        int field_align = 1;
        if (is_array && member->data.variable_decl.array_size) {
            long count = 0;
            if (!semantic_try_constant_int_ext(analyzer, member->data.variable_decl.array_size, &count) || count <= 0) {
                return false;
            }
            KrtSourceType element = field_type;
            element.is_array = false;
            int element_size = 0;
            int element_align = 1;
            if (!semantic_layout_type_size(analyzer, element, depth + 1, &element_size, &element_align)) {
                return false;
            }
            if (element_size <= 0 || count > INT_MAX / element_size) {
                return false;
            }
            field_size = element_size * (int)count;
            field_align = element_align;
        } else if (is_array) {
            field_size = 8;
            field_align = 8;
        } else if (!semantic_layout_type_size(analyzer, field_type, depth + 1, &field_size, &field_align)) {
            return false;
        }
        if (field_size <= 0) {
            field_size = 1;
        }
        if (field_align <= 0) {
            field_align = 1;
        }
        if (field_align > 16) {
            field_align = 16;
        }
        if (offset > INT_MAX - field_align) {
            return false;
        }
        offset = (offset + field_align - 1) & ~(field_align - 1);
        if (offset > INT_MAX - field_size) {
            return false;
        }
        offset += field_size;
        if (field_align > alignment) {
            alignment = field_align;
        }
    }
    if (offset > INT_MAX - alignment) {
        return false;
    }
    int size = (offset + alignment - 1) & ~(alignment - 1);
    if (size <= 0) {
        size = 1;
    }
    *out_size = size;
    *out_align = alignment;
    return true;
}

static bool semantic_layout_type_size(SemanticAnalyzer* analyzer, KrtSourceType type, int depth, int* out_size,
                                      int* out_align) {
    if (!analyzer || !out_size || !out_align || depth > 64) {
        return false;
    }
    if (type.function || type.pointer_depth > 0 || type.is_array) {
        *out_size = 8;
        *out_align = 8;
        return true;
    }
    KrtTokenType token = type.token;
    if (KrtTokenIntegerBits(token) > 0) {
        int size = KrtTokenIntegerSize(token);
        if (size <= 0) {
            return false;
        }
        *out_size = size;
        *out_align = size > 16 ? 16 : size;
        return true;
    }
    switch (token) {
    case TOKEN_BOOL:
    case TOKEN_CHAR:
        *out_size = 1;
        *out_align = 1;
        return true;
    case TOKEN_FLOAT32:
        *out_size = 4;
        *out_align = 4;
        return true;
    case TOKEN_FLOAT64:
        *out_size = 8;
        *out_align = 8;
        return true;
    case TOKEN_TYPE_STRING:
    case TOKEN_STRING:
    case TOKEN_OBJECT:
    case TOKEN_FN:
        *out_size = 8;
        *out_align = 8;
        return true;
    case TOKEN_VOID:
        *out_size = 0;
        *out_align = 1;
        return true;
    case TOKEN_IDENTIFIER: {
        const char* name = type.type_name;
        if (!name) {
            return false;
        }
        SymbolEntry* symbol = semantic_lookup_qualified_class(analyzer, name);
        if (!symbol) {
            symbol = symbol_table_lookup_scope_chain(analyzer->symbol_table, name);
            if (!symbol && analyzer->global_symbol_table) {
                symbol = symbol_table_lookup(analyzer->global_symbol_table, name);
            }
        }
        if (!symbol) {
            return false;
        }
        if (symbol->source_type.function) {
            *out_size = 8;
            *out_align = 8;
            return true;
        }
        const ASTNode* decl = symbol->class_declaration;
        if (decl && decl->is_enum) {
            *out_size = 4;
            *out_align = 4;
            return true;
        }
        if (symbol->declaration_kind == 1 && decl) {
            return semantic_layout_struct_size(analyzer, decl, depth + 1, out_size, out_align);
        }
        *out_size = 8;
        *out_align = 8;
        return true;
    }
    default:
        return false;
    }
}

static bool semantic_expression_impl(SemanticAnalyzer* analyzer, ASTNode* expr) {
    if (!analyzer || !expr) {
        return false;
    }

    switch (expr->type) {
    case AST_NUMBER:
        expr->resolved_type.token = semantic_analyzer_infer_expression_type(analyzer, expr);
        return true;
    case AST_BOOLEAN:
        expr->resolved_type.token = TOKEN_BOOL;
        return true;
    case AST_STRING:
        expr->resolved_type.token = TOKEN_STRING;
        return true;
    case AST_CHAR_LITERAL:
        expr->resolved_type.token = TOKEN_CHAR;
        return true;

    case AST_IDENTIFIER:
        return semantic_analyze_identifier_expression(analyzer, expr);

    case AST_UNSAFE_CALL: {
        int old_mode = analyzer->is_unsafe_mode;
        int old_mem = analyzer->unsafe_mem;
        analyzer->is_unsafe_mode = 1;
        for (int i = 0; i < expr->data.unsafe_call.permission_count; i++) {
            if (expr->data.unsafe_call.permissions[i] &&
                strcmp(expr->data.unsafe_call.permissions[i], "krt.mem") == 0) {
                analyzer->unsafe_mem = 1;
            }
        }
        bool result = semantic_analyzer_analyze_expression(analyzer, expr->data.unsafe_call.expression);
        analyzer->is_unsafe_mode = old_mode;
        analyzer->unsafe_mem = old_mem;
        return result;
    }

    case AST_BINARY_OPERATION: {
        ASTNode* left = expr->data.binary_op.left;
        if (!left || !expr->data.binary_op.right) {
            semantic_analyzer_add_error_at(analyzer, expr, "Binary operation is missing an operand");
            return false;
        }
        if (expr->data.binary_op.operator == TOKEN_ASSIGN && left->type != AST_IDENTIFIER &&
            left->type != AST_ARRAY_ACCESS && left->type != AST_MEMBER_ACCESS &&
            left->type != AST_POINTER_DEREFERENCE) {
            return pointer_error(analyzer, expr, "Assignment requires a writable lvalue");
        }
        bool left_ok = semantic_analyzer_analyze_expression(analyzer, expr->data.binary_op.left);
        KrtTokenType left_type = semantic_analyzer_infer_expression_type(analyzer, left);
        KrtTokenType right_type = semantic_analyzer_infer_expression_type(analyzer, expr->data.binary_op.right);
        bool left_string = left_type == TOKEN_STRING || left_type == TOKEN_TYPE_STRING;
        bool right_string = right_type == TOKEN_STRING || right_type == TOKEN_TYPE_STRING;
        KrtTokenType op = expr->data.binary_op.operator;
        bool arithmetic_op =
            op == TOKEN_PLUS || op == TOKEN_MINUS || op == TOKEN_MULTIPLY || op == TOKEN_DIVIDE || op == TOKEN_MODULO;
        if (left_ok && arithmetic_op && (left_string || right_string) &&
            (op != TOKEN_PLUS || !(left_string && right_string))) {
            semantic_analyzer_add_error_at(analyzer, expr,
                                           "String values only support concatenation with another string");
            return false;
        }
        if (left_ok && op != TOKEN_ASSIGN && (left_type == TOKEN_VOID || right_type == TOKEN_VOID)) {
            semantic_analyzer_add_error_at(analyzer, expr, "A void value cannot be used here");
            return false;
        }
        /* An integer zero divisor is promoted when the dividend is floating. */
        if (left_ok && left_type != TOKEN_FLOAT32 && left_type != TOKEN_FLOAT64 &&
            (op == TOKEN_DIVIDE || op == TOKEN_MODULO)) {
            ASTNode* divisor = expr->data.binary_op.right;
            if (divisor && divisor->type == AST_NUMBER && divisor->is_integer_literal && divisor->integer_value == 0) {
                semantic_analyzer_add_error_at(analyzer, expr, "Division by zero");
                return false;
            }
        }
        if (left_ok && op == TOKEN_ASSIGN && !semantic_check_write_target(analyzer, left)) {
            return false;
        }
        /* Assigning through a member/array marks the base object initialized:
         * `Vec v; v.x = 1; use(v);` must not be reported as read-before-assign. */
        if (left_ok && expr->data.binary_op.operator == TOKEN_ASSIGN) {
            ASTNode* base = NULL;
            if (left->type == AST_MEMBER_ACCESS) {
                base = left->data.member_access.object;
            } else if (left->type == AST_ARRAY_ACCESS) {
                base = left->data.array_access.array;
            }
            if (base && base->type == AST_IDENTIFIER) {
                SymbolEntry* base_symbol =
                    symbol_table_lookup_scope_chain(analyzer->symbol_table, base->data.identifier_name);
                if (base_symbol && base_symbol->type == SYMBOL_VARIABLE) {
                    base_symbol->is_initialized = 1;
                }
            }
        }
        bool right_ok = semantic_analyzer_analyze_expression(analyzer, expr->data.binary_op.right);
        if (left_ok && right_ok && !semantic_check_string_comparison(analyzer, expr)) {
            return false;
        }
        if (left_ok && right_ok && arithmetic_op &&
            (semantic_is_array_value(analyzer, left) ||
             semantic_is_array_value(analyzer, expr->data.binary_op.right))) {
            return pointer_error(analyzer, expr, "Arithmetic requires a scalar or array element");
        }
        return left_ok && right_ok &&
               (op != TOKEN_ASSIGN || semantic_check_assignment_value(analyzer, left, expr->data.binary_op.right));
    }

    case AST_UNARY_OPERATION: {
        ASTNode* operand = expr->data.unary_op.operand;
        if (!operand) {
            semantic_analyzer_add_error_at(analyzer, expr, "Unary operation is missing its operand");
            return false;
        }
        KrtTokenType op = expr->data.unary_op.operator;
        KrtTokenType operand_type = semantic_analyzer_infer_expression_type(analyzer, operand);
        if ((op == TOKEN_MINUS || op == TOKEN_PLUS) &&
            (operand_type == TOKEN_STRING || operand_type == TOKEN_TYPE_STRING || operand_type == TOKEN_VOID)) {
            semantic_analyzer_add_error_at(analyzer, expr, "Arithmetic unary operator cannot be applied here");
            return false;
        }
        return semantic_analyzer_analyze_expression(analyzer, operand);
    }

    case AST_ARRAY_LITERAL: {
        bool ok = true;
        bool seen_string = false;
        bool seen_other = false;
        for (int i = 0; i < expr->data.array_literal.element_count; i++) {
            if (!semantic_analyzer_analyze_expression(analyzer, expr->data.array_literal.elements[i])) {
                ok = false;
                continue;
            }
            KrtTokenType element = expr->data.array_literal.elements[i]->resolved_type.token;
            if (element == TOKEN_STRING || element == TOKEN_TYPE_STRING) {
                seen_string = true;
            } else if (element != TOKEN_EOF && element != TOKEN_NULL && element != TOKEN_UNKNOWN) {
                seen_other = true;
            }
        }
        if (seen_string && seen_other) {
            semantic_analyzer_add_error_at(analyzer, expr, "Array literal mixes string and non-string elements");
            return false;
        }
        return ok;
    }

    case AST_TUPLE_EXPRESSION:
        for (int i = 0; i < expr->data.tuple_expr.element_count; i++) {
            ASTNode* element = expr->data.tuple_expr.elements[i];
            if (!element || !semantic_analyzer_analyze_expression(analyzer, element)) {
                return false;
            }
            KrtTokenType element_type = element->resolved_type.token;
            if (element_type == TOKEN_INT128 || element_type == TOKEN_UINT128 || element_type == TOKEN_FLOAT32 ||
                element_type == TOKEN_FLOAT64) {
                semantic_analyzer_add_error_at(analyzer, element,
                                               "Tuple elements cannot have type int128, uint128, float32, or float64");
                return false;
            }
        }
        expr->resolved_type.token = TOKEN_IDENTIFIER;
        semantic_record_tuple_binding(analyzer, expr, NULL, expr);
        return true;

    case AST_CALL:
        if (!expr->data.call.object && expr->data.call.name &&
            (!strcmp(expr->data.call.name, "__krt_target_minios") ||
             !strcmp(expr->data.call.name, "__krt_target_windows"))) {
            if (expr->data.call.argument_count != 0) {
                semantic_analyzer_add_error_at(analyzer, expr, "%s expects no arguments", expr->data.call.name);
                return false;
            }
            expr->type = AST_BOOLEAN;
            expr->data.boolean_value = 0;
            expr->resolved_type = (KrtSourceType){.token = TOKEN_BOOL};
            return true;
        }
        return semantic_analyzer_analyze_function_call(analyzer, expr);

    case AST_ASSIGNMENT: {
        const char* var_name = expr->data.assignment.name;
        SymbolEntry* symbol = semantic_lookup_value(analyzer, expr, var_name);
        if (!symbol) {
            semantic_analyzer_add_error_at(analyzer, expr, "Undefined variable: %s", var_name);
            return false;
        }
        if (symbol->type == SYMBOL_FIELD && analyzer->lambda_depth > 0) {
            if (!semantic_rewrite_implicit_field_assignment(analyzer, expr)) {
                return false;
            }
            return semantic_analyzer_analyze_expression(analyzer, expr);
        }
        if (!semantic_check_assignable(analyzer, expr, var_name, symbol)) {
            return false;
        }
        symbol->is_initialized = 1;
        ASTNode* value = expr->data.assignment.value;
        if (!semantic_analyzer_analyze_expression(analyzer, value) ||
            !semantic_check_rebinding(analyzer, symbol, value)) {
            return false;
        }
        symbol->tuple_arity = semantic_tuple_arity(analyzer, value);
        semantic_record_tuple_binding(analyzer, NULL, symbol, value);
        return true;
    }

    case AST_COMPOUND_ASSIGNMENT: {
        const char* var_name = expr->data.compound_assignment.name;
        SymbolEntry* symbol = semantic_lookup_value(analyzer, expr, var_name);
        if (!symbol) {
            semantic_analyzer_add_error_at(analyzer, expr, "Undefined variable: %s", var_name);
            return false;
        }
        if (symbol->type == SYMBOL_FIELD && analyzer->lambda_depth > 0) {
            if (!semantic_rewrite_implicit_field_compound_assignment(analyzer, expr)) {
                return false;
            }
            return semantic_analyzer_analyze_expression(analyzer, expr);
        }
        if (!semantic_check_assignable(analyzer, expr, var_name, symbol)) {
            return false;
        }
        symbol->is_initialized = 1;
        return semantic_analyzer_analyze_expression(analyzer, expr->data.compound_assignment.value);
    }

    case AST_TERNARY_OPERATION:
        return semantic_analyze_ternary_expression(analyzer, expr);

    case AST_NEW_EXPRESSION:
        return semantic_analyze_new_expression(analyzer, expr);

    case AST_NEW_ARRAY_EXPRESSION: {

        KrtTokenType type_token = expr->data.new_array_expr.type_token;

        bool known_type = (type_token >= TOKEN_INT2 && type_token < TOKEN_VOID) || type_token == TOKEN_TYPE_STRING;
        if (type_token == TOKEN_IDENTIFIER) {
            const char* name = expr->data.new_array_expr.element_type;
            known_type = semantic_analyzer_lookup_class(analyzer, name) != NULL;
            if (!known_type) {
                semantic_try_lazy_import_class(analyzer, name);
                known_type = semantic_analyzer_lookup_class(analyzer, name) != NULL;
            }
        }
        if (known_type) {
            return semantic_check_array_length(analyzer, expr->data.new_array_expr.size);
        }

        semantic_analyzer_add_error(analyzer, "Unknown or invalid array element type: %s",
                                    expr->data.new_array_expr.element_type);
        return false;
    }

    case AST_MEMBER_ACCESS:
        return semantic_analyze_member_access(analyzer, expr);

    case AST_ARRAY_ACCESS: {
        ASTNode* array = expr->data.array_access.array;
        ASTNode* index = expr->data.array_access.index;
        bool array_ok = semantic_analyzer_analyze_expression(analyzer, array);
        bool index_ok = semantic_analyzer_analyze_expression(analyzer, index);
        if (index_ok && !semantic_check_array_index(analyzer, expr, index)) {
            return false;
        }
        if (array_ok &&
            !semantic_validate_array_access(analyzer, expr, array, index, "Attempting to access non-array as array")) {
            return false;
        }
        return array_ok && index_ok;
    }

    case AST_LAMBDA_EXPRESSION:
        return semantic_analyze_lambda(analyzer, expr);

    case AST_LINQ_QUERY: {
        bool ok = true;

        if (expr->data.linq_query.from_clause) {
            bool sub = semantic_analyzer_analyze_expression(analyzer,
                                                            expr->data.linq_query.from_clause->data.linq_from.source);
            ok = sub && ok;
        }

        for (int i = 0; i < expr->data.linq_query.clause_count; i++) {
            ASTNode* clause = expr->data.linq_query.clauses[i];
            if (!clause) {
                semantic_analyzer_add_error_at(analyzer, expr, "LINQ query has a null clause");
                ok = false;
                continue;
            }
            if (clause->type == AST_LINQ_WHERE) {
                bool sub = semantic_analyzer_analyze_expression(analyzer, clause->data.linq_where.condition);
                ok = sub && ok;
            } else if (clause->type == AST_LINQ_ORDERBY) {
                bool sub = semantic_analyzer_analyze_expression(analyzer, clause->data.linq_orderby.expression);
                ok = sub && ok;
            } else {
                semantic_analyzer_add_error_at(analyzer, clause, "Unsupported LINQ clause");
                ok = false;
            }
        }

        if (expr->data.linq_query.select_clause) {
            bool sub = semantic_analyzer_analyze_expression(
                analyzer, expr->data.linq_query.select_clause->data.linq_select.expression);
            ok = sub && ok;
            if (sub && expr->data.linq_query.select_clause->data.linq_select.expression->resolved_type.token) {
                expr->resolved_type = expr->data.linq_query.select_clause->data.linq_select.expression->resolved_type;
            }
        }

        return ok;
    }

    case AST_TUPLE_ELEMENT_ACCESS: {
        ASTNode* tuple = expr->data.tuple_element_access.tuple;
        if (!semantic_analyzer_analyze_expression(analyzer, tuple)) {
            return false;
        }
        int index = expr->data.tuple_element_access.index;
        int arity = semantic_tuple_arity(analyzer, tuple);
        /* Tuple slots occupy eight bytes and the IR stores byte offsets in an int. */
        if (index < 0 || index > INT_MAX / 8 || (arity > 0 && index >= arity)) {
            semantic_analyzer_add_error_at(analyzer, expr, "Tuple element index is out of bounds");
            return false;
        }
        KrtSourceType element;
        if (semantic_tuple_element_type(analyzer, tuple, index, &element)) {
            expr->resolved_type = element;
        } else {
            expr->resolved_type = (KrtSourceType){.token = TOKEN_UINT64};
        }
        return true;
    }

    case AST_AS_EXPRESSION: {
        ASTNode* value = expr->data.as_expr.expression;
        if (!semantic_analyzer_analyze_expression(analyzer, value)) {
            return false;
        }
        KrtSourceType source = value->resolved_type;
        if (KrtSourceIsPointer(source) || KrtSourceIsPointer(expr->declared_type) ||
            (source.token != TOKEN_OBJECT && source.token != TOKEN_NULL &&
             (source.token != TOKEN_IDENTIFIER || !source.type_name ||
              !semantic_analyzer_lookup_class(analyzer, source.type_name)))) {
            return pointer_error(analyzer, expr, "'as' requires an object or class reference");
        }
        const char* type_name = expr->data.as_expr.type_name;
        if (type_name) {
            if (!semantic_analyzer_lookup_class(analyzer, type_name)) {
                semantic_analyzer_add_error_at(analyzer, expr, "Unknown type in 'as': %s", type_name);
                return false;
            }
            /* `as` yields a nullable reference. */
            expr->resolved_type =
                (KrtSourceType){.token = TOKEN_IDENTIFIER, .type_name = (char*)type_name, .nullable = 1};
        } else {
            expr->resolved_type = expr->declared_type;
        }
        return true;
    }

    case AST_AWAIT_EXPRESSION: {
        ASTNode* value_expr = expr->data.await_expr.expression;
        if (!semantic_analyzer_analyze_expression(analyzer, value_expr)) {
            return false;
        }
        /* Awaiting an already-produced value yields that value. */
        expr->resolved_type = value_expr->resolved_type;
        return true;
    }

    case AST_INTERPOLATED_STRING: {
        bool ok = true;
        for (int i = 0; i < expr->data.interpolated_string.expression_count; i++) {
            ASTNode* value_expr = expr->data.interpolated_string.expressions[i];
            if (!semantic_analyzer_analyze_expression(analyzer, value_expr)) {
                ok = false;
                continue;
            }
            /* The lowering concatenates strings; anything else would be
             * reinterpreted as a pointer. */
            KrtTokenType value_type = semantic_analyzer_infer_expression_type(analyzer, value_expr);
            if (value_type != TOKEN_STRING && value_type != TOKEN_TYPE_STRING && value_type != TOKEN_NULL) {
                semantic_analyzer_add_error_at(analyzer, expr, "Interpolation requires a string value (got token %d)",
                                               (int)value_type);
                ok = false;
            }
        }
        expr->resolved_type.token = TOKEN_STRING;
        return ok;
    }

    case AST_NULL_COALESCING: {
        ASTNode* left = expr->data.null_coalescing.left;
        ASTNode* right = expr->data.null_coalescing.right;
        bool left_ok = semantic_analyzer_analyze_expression(analyzer, left);
        bool right_ok = semantic_analyzer_analyze_expression(analyzer, right);
        if (!left_ok || !right_ok) {
            return false;
        }
        if (left->resolved_type.token == TOKEN_NULL) {
            expr->resolved_type = right->resolved_type;
            return true;
        }
        expr->resolved_type = left->resolved_type;
        if (KrtSourceIsPointer(expr->resolved_type) || expr->resolved_type.is_array) {
            bool right_reference = right->type == AST_NULL || right->resolved_type.token == TOKEN_NULL ||
                                   right->type == AST_ARRAY_LITERAL || right->type == AST_NEW_ARRAY_EXPRESSION ||
                                   right->type == AST_TERNARY_OPERATION || right->type == AST_NULL_CONDITIONAL ||
                                   right->type == AST_NULL_COALESCING || right->resolved_type.is_array ||
                                   KrtSourceIsPointer(right->resolved_type);
            if (right_reference) {
                /* `left ?? right` is only nullable when the fallback can be null. */
                expr->resolved_type.nullable = right->type == AST_NULL || right->resolved_type.token == TOKEN_NULL ||
                                               right->resolved_type.nullable;
            }
        }
        return pointer_assignable(analyzer, expr, left->resolved_type, right->resolved_type);
    }

    case AST_NULL_CONDITIONAL: {
        ASTNode* object = expr->data.null_conditional.expression;
        if (!object || !semantic_analyzer_analyze_expression(analyzer, object)) {
            return false;
        }
        const char* member_name = expr->data.null_conditional.member_name;
        SymbolEntry* owner = semantic_instance_class(analyzer, object);
        if (!owner || !member_name) {
            semantic_analyzer_add_error_at(analyzer, expr, "Cannot resolve null-conditional access");
            return false;
        }
        const char* name = owner->name;
        SymbolEntry* field = semantic_find_field(analyzer, &owner, member_name);
        if (!field) {
            semantic_analyzer_add_error_at(analyzer, expr, "Undefined member '%s' in class '%s'", member_name, name);
            return false;
        }
        return semantic_resolve_field(analyzer, expr, owner, field);
    }

    case AST_CAST_EXPRESSION: {
        if (!expr->data.cast_expr.expression) {
            semantic_analyzer_add_error_at(analyzer, expr, "Cast expression has no operand");
            return false;
        }
        return semantic_analyzer_analyze_expression(analyzer, expr->data.cast_expr.expression);
    }

    case AST_THIS:
    case AST_BASE:
        if (analyzer->lambda_depth > 0) {
            semantic_rewrite_this_in_lambda(analyzer, expr);
            return semantic_analyze_identifier_expression(analyzer, expr);
        }
        return true;
    case AST_NULL:
        return true;

    case AST_POINTER_TYPE:
    case AST_TUPLE_TYPE:
    case AST_DELEGATE_TYPE:
        /* sizeof yields a machine word, not an int32; IR emits a 64-bit one. */
        expr->resolved_type.token = KrtTokenIntegerType(64, true);
        return true;

    case AST_SIZEOF_EXPRESSION: {
        /* sizeof yields a machine word, not an int32; IR emits a 64-bit one. */
        expr->resolved_type.token = KrtTokenIntegerType(64, true);
        KrtSourceType type = expr->declared_type;
        if (!type.token) {
            type.token = expr->data.sizeof_expr.type_token;
            type.type_name = expr->data.sizeof_expr.type_name;
        }
        int size = 0;
        int align = 1;
        if (!semantic_layout_type_size(analyzer, type, 0, &size, &align)) {
            semantic_analyzer_add_error_at(analyzer, expr, "Cannot determine sizeof type");
            return false;
        }
        expr->data.sizeof_expr.resolved_size = size;
        expr->data.sizeof_expr.size_resolved = true;
        return true;
    }

    default:
        semantic_analyzer_add_error_at(analyzer, expr, "Unsupported expression node kind %d", (int)expr->type);
        return false;
    }
}

#include "CallAnalysis.inc"

static bool semantic_bind_class_name(SemanticAnalyzer* analyzer, SymbolEntry* symbol, const char* name) {
    if (!symbol->class_type_name) {
        symbol->class_type_name = KRT_STRDUP(name);
        if (!symbol->class_type_name) {
            semantic_analyzer_add_error(analyzer, "Out of memory while naming class type");
            return false;
        }
    }
    return true;
}

bool semantic_analyzer_analyze_variable_decl(SemanticAnalyzer* analyzer, ASTNode* var_decl) {
    if (!analyzer || !var_decl) {
        return false;
    }

    const char* var_name = var_decl->data.variable_decl.name;
    int is_let = var_decl->data.variable_decl.is_let;

    if (!var_name) {
        semantic_analyzer_add_error_at(analyzer, var_decl, "Variable declaration is missing its name");
        return false;
    }

    if (var_decl->data.variable_decl.pointer_depth > 0 && !analyzer->unsafe_mem && analyzer->point_depth == 0) {
        semantic_analyzer_add_error_at(
            analyzer, var_decl, "Pointer variable '%s' requires unsafe(using krt.mem;) or a Point block", var_name);
        return false;
    }

    if (is_let) {

        if (!analyzer->symbol_table->current_scope) {
            semantic_analyzer_add_error_at(analyzer, var_decl, "let is used outside any scope");
            return false;
        }
        if (analyzer->symbol_table->current_scope->scope_level == KRT_GLOBAL_SCOPE_LEVEL) {
            semantic_analyzer_add_error_at(analyzer, var_decl, "let cannot be used at global scope, use var instead");
            return false;
        }
    }

    SymbolEntry* existing = symbol_table_lookup_current_scope(analyzer->symbol_table, var_name);
    if (existing) {
        semantic_analyzer_add_error_at(analyzer, var_decl, "Variable %s already declared", var_name);
        return false;
    }

    if (var_decl->data.variable_decl.template_instantiation_type) {

        char* template_type = var_decl->data.variable_decl.template_instantiation_type;

        char* bracket_pos = strchr(template_type, '<');
        if (bracket_pos && !semantic_analyzer_lookup_class(analyzer, template_type)) {

            int base_type_len = bracket_pos - template_type;
            char* base_type = KRT_MALLOC(base_type_len + 1);
            if (base_type) {
                strncpy(base_type, template_type, base_type_len);
                base_type[base_type_len] = '\0';

                char* args_start = bracket_pos + 1;
                char* args_end = strrchr(args_start, '>');
                if (args_end) {
                    int args_len = args_end - args_start;
                    char* args_str = KRT_MALLOC(args_len + 1);
                    if (args_str) {
                        strncpy(args_str, args_start, args_len);
                        args_str[args_len] = '\0';

                        char** type_args = KRT_MALLOC(sizeof(char*));
                        if (!type_args) {
                            semantic_analyzer_add_error(analyzer, "Out of memory while parsing template arguments");
                            KRT_FREE(args_str);
                            KRT_FREE(base_type);
                            return false;
                        }
                        int arg_count = 0;
                        if (strlen(args_str) > 0) {
                            type_args[0] = KRT_STRDUP(args_str);
                            if (!type_args[0]) {
                                KRT_FREE(type_args);
                                semantic_analyzer_add_error(analyzer, "Out of memory while parsing template arguments");
                                KRT_FREE(args_str);
                                KRT_FREE(base_type);
                                return false;
                            }
                            arg_count = 1;
                        }

                        bool valid = arg_count > 0 && semantic_analyzer_analyze_generic_instantiation(
                                                          analyzer, base_type, (const char**)type_args, arg_count);

                        for (int i = 0; i < arg_count; i++) {
                            if (type_args[i]) {
                                KRT_FREE(type_args[i]);
                            }
                        }
                        KRT_FREE(type_args);
                        KRT_FREE(args_str);
                        KRT_FREE(base_type);

                        if (!valid) {
                            semantic_analyzer_add_error(analyzer, "Invalid template instantiation: %s", template_type);
                            return false;
                        }
                    } else {
                        semantic_analyzer_add_error(analyzer, "Out of memory while parsing template arguments");
                        KRT_FREE(base_type);
                        return false;
                    }
                } else {
                    semantic_analyzer_add_error_at(analyzer, var_decl, "Unterminated template instantiation: %s",
                                                   template_type);
                    KRT_FREE(base_type);
                    return false;
                }
            } else {
                semantic_analyzer_add_error(analyzer, "Out of memory while parsing template type");
                return false;
            }
        }
    }

    const char* current_class = semantic_analyzer_get_current_class_context(analyzer);
    /* Only a declaration directly in the class body is a field; a local
     * inside a method must stay a variable. */
    SymbolType symbol_type = SYMBOL_VARIABLE;
    if (current_class && analyzer->symbol_table->current_scope &&
        analyzer->symbol_table->current_scope->scope_level == KRT_GLOBAL_SCOPE_LEVEL) {
        symbol_type = SYMBOL_FIELD;
    }

    SymbolEntry* symbol = symbol_table_define(analyzer->symbol_table, var_name, symbol_type, 0, NULL);
    if (!symbol) {
        semantic_analyzer_add_error(analyzer, "Failed to declare variable %s", var_name);
        return false;
    }

    symbol->value_type = var_decl->data.variable_decl.type;
    symbol->access = var_decl->data.variable_decl.access;
    symbol->const_array_size = -1;
    /* A sized declaration allocates zero-filled storage even without an
     * initializer. An unsized array reference still needs an assignment. */
    symbol->is_initialized = var_decl->data.variable_decl.value != NULL ||
                             (var_decl->data.variable_decl.is_array && var_decl->data.variable_decl.array_size);
    symbol->was_read = 0;

    if (var_decl->data.variable_decl.type == TOKEN_IDENTIFIER &&
        var_decl->data.variable_decl.template_instantiation_type) {
        SymbolEntry* cls_sym =
            semantic_analyzer_lookup_class(analyzer, var_decl->data.variable_decl.template_instantiation_type);
        if (cls_sym && cls_sym->type == SYMBOL_CLASS &&
            !semantic_bind_class_name(analyzer, symbol, var_decl->data.variable_decl.template_instantiation_type)) {
            goto fail;
        }
    }

    if (var_decl->data.variable_decl.is_array) {
        symbol->is_array = 1;

        if (var_decl->data.variable_decl.array_size) {
            if (!semantic_check_array_length(analyzer, var_decl->data.variable_decl.array_size)) {
                goto fail;
            }
            long size;
            if (semantic_try_constant_int_ext(analyzer, var_decl->data.variable_decl.array_size, &size) && size >= 0) {
                symbol->const_array_size = size;
            } else {
                semantic_analyzer_add_warning(analyzer,
                                              "Array size is not a constant expression; length tracking disabled");
            }
        }
    }

    /* int32[] a = new int32[3]; */
    if (var_decl->data.variable_decl.value && var_decl->data.variable_decl.value->type == AST_NEW_ARRAY_EXPRESSION) {
        ASTNode* size = var_decl->data.variable_decl.value->data.new_array_expr.size;
        long n;
        if (semantic_try_constant_int_ext(analyzer, size, &n) && n >= 0) {
            symbol->const_array_size = n;
        }
    }

    KrtSourceType type = var_decl->declared_type;
    if (!type.token) {
        type.token = var_decl->data.variable_decl.type;
    }
    /* `void*` is a valid pointer type; only a plain void variable is invalid. */
    if ((type.token == TOKEN_VOID || var_decl->data.variable_decl.type == TOKEN_VOID) && type.pointer_depth == 0) {
        semantic_analyzer_add_error_at(analyzer, var_decl, "Cannot declare a variable of type void");
        goto fail;
    }
    if (type.token == TOKEN_IDENTIFIER && type.type_name) {
        /* `NoSuchType x;` and `NoSuchType* p;` used to compile silently. */
        SymbolEntry* type_symbol = semantic_lookup_qualified_class(analyzer, type.type_name);
        if (!type_symbol) {
            SymbolEntry* named = symbol_table_lookup_scope_chain(analyzer->symbol_table, type.type_name);
            if (!named && analyzer->global_symbol_table) {
                named = symbol_table_lookup(analyzer->global_symbol_table, type.type_name);
            }
            if (named && named->type == SYMBOL_CLASS && named->source_type.function) {
                type_symbol = named;
            }
        }
        if (!type_symbol) {
            semantic_analyzer_add_error_at(analyzer, var_decl, "Undefined type: %s", type.type_name);
            goto fail;
        }
        if (!KrtSourceIsPointer(type) && type_symbol->source_type.function) {
            /* A delegate name is a function type; calling the variable is an
             * indirect call. */
            type.function = type_symbol->source_type.function;
            type.token = TOKEN_FN;
        }
        if (!semantic_bind_class_name(analyzer, symbol, type.type_name)) {
            goto fail;
        }
        var_decl->data.variable_decl.type = TOKEN_IDENTIFIER;
    }
    if (var_decl->data.variable_decl.value) {
        ASTNode* value = var_decl->data.variable_decl.value;
        if (!semantic_analyzer_analyze_expression(analyzer, value)) {
            goto fail;
        }
        symbol->tuple_arity = semantic_tuple_arity(analyzer, value);
        if (symbol_type == SYMBOL_VARIABLE && semantic_expression_is_stackalloc(analyzer, value)) {
            symbol->stack_offset = KRT_SEMANTIC_STACKALLOC_PROVENANCE;
        }
        if (type.token == TOKEN_AUTO) {
            type = value->resolved_type;
            if (type.token == TOKEN_VOID && type.pointer_depth == 0) {
                semantic_analyzer_add_error_at(analyzer, var_decl, "Cannot declare a variable of type void");
                goto fail;
            }
            if (!KrtSourceIsPointer(type) && semantic_is_array_value(analyzer, value)) {
                symbol->is_array = true;
                var_decl->data.variable_decl.is_array = true;
            }
            /* Method lookup on inferred instances needs the concrete class
             * name, including the arguments of a generic instantiation. */
            if (type.token == TOKEN_IDENTIFIER && type.type_name && !KrtSourceIsPointer(type) && !symbol->is_array &&
                semantic_lookup_qualified_class(analyzer, type.type_name) &&
                !semantic_bind_class_name(analyzer, symbol, type.type_name)) {
                goto fail;
            }
        }
        if (symbol->is_array && value->type == AST_ARRAY_LITERAL && symbol->const_array_size < 0) {
            symbol->const_array_size = value->data.array_literal.element_count;
        }
        if (!semantic_check_storage_value(analyzer, value, type, symbol->is_array) ||
            (!symbol->is_array && !semantic_check_integer_initializer(analyzer, value, type))) {
            goto fail;
        }
        bool pointer_array_literal = symbol->is_array && KrtSourceIsPointer(type) && value->type == AST_ARRAY_LITERAL;
        if (!pointer_array_literal && !pointer_assignable(analyzer, var_decl, type, value->resolved_type)) {
            goto fail;
        }
    } else if (KrtSourceIsPointer(type) && !type.nullable) {
        pointer_error(analyzer, var_decl, "Non-nullable pointer requires an initializer");
        goto fail;
    } else if (KrtSourceIsPointer(type) && !symbol->is_array) {
        /* A nullable pointer has a defined null value even if the local
         * slot was used in an earlier iteration of the enclosing loop. */
        symbol->is_initialized = 1;
    }
    /* Function types (delegates) are values, not memory pointers. */
    if (KrtSourceIsPointer(type) && !type.function && !require_memory_permission(analyzer, var_decl)) {
        goto fail;
    }
    if (var_decl->data.variable_decl.value) {
        semantic_record_tuple_binding(analyzer, NULL, symbol, var_decl->data.variable_decl.value);
    }
    var_decl->resolved_type = symbol->source_type = type;
    /* The AST's declared type is left untouched; IrGen reads resolved_type
     * first and falls back to the declared token. */
    symbol->value_type = KrtSourceStorage(type);
    return true;

fail:
    KrtSymbolTableRemoveDeclared(analyzer->symbol_table, symbol);
    return false;
}

bool semantic_analyzer_analyze_static_variable_decl(SemanticAnalyzer* analyzer, ASTNode* var_decl) {
    if (!analyzer || !var_decl) {
        return false;
    }
    const char* var_name = var_decl->data.static_variable_decl.name;
    if (!var_name) {
        semantic_analyzer_add_error_at(analyzer, var_decl, "Static variable declaration is missing its name");
        return false;
    }
    if (var_decl->data.variable_decl.pointer_depth > 0 && !analyzer->unsafe_mem && analyzer->point_depth == 0) {
        semantic_analyzer_add_error_at(
            analyzer, var_decl, "Pointer variable '%s' requires unsafe(using krt.mem;) or a Point block", var_name);
        return false;
    }
    KrtSourceType type = var_decl->declared_type;
    if (!type.token) {
        type.token = var_decl->data.static_variable_decl.type;
    }
    if ((type.token == TOKEN_VOID || var_decl->data.static_variable_decl.type == TOKEN_VOID) &&
        type.pointer_depth == 0) {
        semantic_analyzer_add_error_at(analyzer, var_decl, "Cannot declare a variable of type void");
        return false;
    }
    if (type.token == TOKEN_IDENTIFIER && type.type_name) {
        SymbolEntry* type_symbol = semantic_lookup_qualified_class(analyzer, type.type_name);
        if (!type_symbol) {
            SymbolEntry* named = symbol_table_lookup_scope_chain(analyzer->symbol_table, type.type_name);
            if (!named && analyzer->global_symbol_table) {
                named = symbol_table_lookup(analyzer->global_symbol_table, type.type_name);
            }
            if (named && named->type == SYMBOL_CLASS && named->source_type.function) {
                type_symbol = named;
            }
        }
        if (!type_symbol) {
            semantic_analyzer_add_error_at(analyzer, var_decl, "Undefined type: %s", type.type_name);
            return false;
        }
        if (!KrtSourceIsPointer(type) && type_symbol->source_type.function) {
            type.function = type_symbol->source_type.function;
            type.token = TOKEN_FN;
        }
    }
    SymbolEntry* symbol = symbol_table_define(analyzer->symbol_table, var_name, SYMBOL_STATIC_FIELD, 0, NULL);
    if (!symbol) {
        semantic_analyzer_add_error(analyzer, "Failed to declare static variable %s", var_name);
        return false;
    }
    symbol->value_type = var_decl->data.static_variable_decl.type;
    symbol->is_const = var_decl->data.static_variable_decl.is_const;
    symbol->is_array = var_decl->data.static_variable_decl.is_array;
    symbol->access = var_decl->data.variable_decl.access;
    symbol->const_array_size = -1;
    symbol->is_initialized = 1;
    symbol->was_read = 0;
    ASTNode* size = var_decl->data.static_variable_decl.array_size;
    if (size) {
        if (!semantic_check_array_length(analyzer, size)) {
            goto fail;
        }
        long n;
        if (semantic_try_constant_int_ext(analyzer, size, &n) && n >= 0) {
            symbol->const_array_size = n;
        }
    }
    ASTNode* value = var_decl->data.static_variable_decl.value;
    if (value) {
        if (!semantic_analyzer_analyze_expression(analyzer, value)) {
            goto fail;
        }
        if (type.token == TOKEN_AUTO) {
            type = value->resolved_type;
            if (type.token == TOKEN_VOID && type.pointer_depth == 0) {
                semantic_analyzer_add_error_at(analyzer, var_decl, "Cannot declare a variable of type void");
                goto fail;
            }
            if (!KrtSourceIsPointer(type) && semantic_is_array_value(analyzer, value)) {
                symbol->is_array = true;
                var_decl->data.static_variable_decl.is_array = 1;
            }
        }
        if (symbol->is_array && value->type == AST_ARRAY_LITERAL && symbol->const_array_size < 0) {
            symbol->const_array_size = value->data.array_literal.element_count;
        }
        if (symbol->is_array && value->type == AST_NEW_ARRAY_EXPRESSION) {
            long n;
            if (semantic_try_constant_int_ext(analyzer, value->data.new_array_expr.size, &n) && n >= 0) {
                symbol->const_array_size = n;
            }
        }
        if (!semantic_check_storage_value(analyzer, value, type, symbol->is_array) ||
            (!symbol->is_array && !semantic_check_integer_initializer(analyzer, value, type))) {
            goto fail;
        }
        bool pointer_array_literal = symbol->is_array && KrtSourceIsPointer(type) && value->type == AST_ARRAY_LITERAL;
        if (!pointer_array_literal && !pointer_assignable(analyzer, var_decl, type, value->resolved_type)) {
            goto fail;
        }
    } else {
        if (type.token == TOKEN_AUTO) {
            semantic_analyzer_add_error_at(analyzer, var_decl,
                                           "Cannot infer type for auto variable without an initializer");
            goto fail;
        }
        if (KrtSourceIsPointer(type) && !type.nullable) {
            pointer_error(analyzer, var_decl, "Non-nullable pointer requires an initializer");
            goto fail;
        }
    }
    if (type.token == TOKEN_IDENTIFIER && type.type_name && semantic_lookup_qualified_class(analyzer, type.type_name) &&
        !semantic_bind_class_name(analyzer, symbol, type.type_name)) {
        goto fail;
    }
    if (KrtSourceIsPointer(type) && !type.function && !require_memory_permission(analyzer, var_decl)) {
        goto fail;
    }
    if (value) {
        if (symbol->is_const && !symbol->is_array) {
            long const_value;
            if (semantic_try_constant_int_ext(analyzer, value, &const_value)) {
                semantic_record_const_int(analyzer, symbol, const_value);
            }
        }
        semantic_record_tuple_binding(analyzer, NULL, symbol, value);
    }
    symbol->source_type = type;
    symbol->value_type = KrtSourceStorage(type);
    var_decl->resolved_type = type;
    return true;

fail:
    KrtSymbolTableRemoveDeclared(analyzer->symbol_table, symbol);
    return false;
}

static bool semantic_analyze_stmt_assignment(SemanticAnalyzer* analyzer, ASTNode* stmt) {
    const char* var_name = stmt->data.assignment.name;
    if (!var_name) {
        semantic_analyzer_add_error_at(analyzer, stmt, "Assignment target is missing its name");
        return false;
    }
    SymbolEntry* symbol = semantic_lookup_value(analyzer, stmt, var_name);
    if (!symbol) {
        semantic_analyzer_add_error_at(analyzer, stmt, "Undefined variable: %s", var_name);
        return false;
    }
    if (symbol->type == SYMBOL_FIELD && analyzer->lambda_depth > 0) {
        if (!semantic_rewrite_implicit_field_assignment(analyzer, stmt)) {
            return false;
        }
        return semantic_analyzer_analyze_expression(analyzer, stmt);
    }
    if (!semantic_check_assignable(analyzer, stmt, var_name, symbol)) {
        return false;
    }
    symbol->is_initialized = 1;
    stmt->is_ref_binding = symbol->source_type.is_ref;
    stmt->resolved_type = symbol->source_type;
    stmt->resolved_type.is_ref = false;
    ASTNode* value = stmt->data.assignment.value;
    if (!semantic_analyzer_analyze_expression(analyzer, value)) {
        return false;
    }
    if (symbol->type == SYMBOL_VARIABLE) {
        symbol->stack_offset =
            semantic_expression_is_stackalloc(analyzer, value) ? KRT_SEMANTIC_STACKALLOC_PROVENANCE : 0;
    }
    if (!semantic_check_rebinding(analyzer, symbol, value)) {
        return false;
    }
    symbol->tuple_arity = semantic_tuple_arity(analyzer, value);
    semantic_record_tuple_binding(analyzer, NULL, symbol, value);
    return true;
}
static bool semantic_analyze_stmt_compound_assignment(SemanticAnalyzer* analyzer, ASTNode* stmt) {
    const char* var_name = stmt->data.compound_assignment.name;
    if (!var_name) {
        semantic_analyzer_add_error_at(analyzer, stmt, "Assignment target is missing its name");
        return false;
    }
    SymbolEntry* symbol = semantic_lookup_value(analyzer, stmt, var_name);
    if (!symbol) {
        semantic_analyzer_add_error_at(analyzer, stmt, "Undefined variable: %s", var_name);
        return false;
    }
    if (symbol->type == SYMBOL_FIELD && analyzer->lambda_depth > 0) {
        if (!semantic_rewrite_implicit_field_compound_assignment(analyzer, stmt)) {
            return false;
        }
        return semantic_analyzer_analyze_expression(analyzer, stmt);
    }
    if (!semantic_check_assignable(analyzer, stmt, var_name, symbol)) {
        return false;
    }
    if (!semantic_analyzer_analyze_expression(analyzer, stmt->data.compound_assignment.value)) {
        return false;
    }
    symbol->is_initialized = 1;
    stmt->is_ref_binding = symbol->source_type.is_ref;
    stmt->resolved_type = symbol->source_type;
    stmt->resolved_type.is_ref = false;
    if (symbol->is_array || semantic_is_array_value(analyzer, stmt->data.compound_assignment.value)) {
        return pointer_error(analyzer, stmt, "Compound assignment requires a scalar or array element");
    }
    KrtTokenType op = stmt->data.compound_assignment.operator;
    if (!KrtSourceIsPointer(stmt->resolved_type) &&
        (stmt->resolved_type.token == TOKEN_STRING || stmt->resolved_type.token == TOKEN_TYPE_STRING)) {
        KrtTokenType value_type = stmt->data.compound_assignment.value->resolved_type.token;
        bool value_ok = value_type == TOKEN_STRING || value_type == TOKEN_TYPE_STRING || value_type == TOKEN_NULL ||
                        stmt->data.compound_assignment.value->type == AST_NULL;
        if (op != TOKEN_PLUS_ASSIGN) {
            semantic_analyzer_add_error_at(analyzer, stmt, "String values only support += concatenation");
            return false;
        }
        if (!value_ok) {
            semantic_analyzer_add_error_at(analyzer, stmt, "String concatenation requires another string or null");
            return false;
        }
        return true;
    }
    return pointer_update_assignable(analyzer, stmt, stmt->resolved_type,
                                     stmt->data.compound_assignment.value->resolved_type, op);
}
static bool semantic_analyze_stmt_array_assignment(SemanticAnalyzer* analyzer, ASTNode* stmt) {
    ASTNode* array = stmt->data.array_assignment.array;
    ASTNode* index = stmt->data.array_assignment.index;
    ASTNode* value = stmt->data.array_assignment.value;
    bool array_ok = semantic_analyzer_analyze_expression(analyzer, array);
    bool index_ok = semantic_analyzer_analyze_expression(analyzer, index);
    bool value_ok = semantic_analyzer_analyze_expression(analyzer, value);
    if (!array_ok || !index_ok || !value_ok) {
        return false;
    }
    if (!semantic_check_array_index(analyzer, stmt, index) ||
        !semantic_validate_array_access(analyzer, stmt, array, index, "Attempting to assign to non-array as array")) {
        return false;
    }
    if (KrtSourceIsPointer(array->resolved_type) && !semantic_expression_is_array_container(analyzer, array)) {
        return analyze_pointer_index(analyzer, stmt, array, index, value);
    }
    KrtSourceType element;
    if (!semantic_array_element_source_type(analyzer, array, &element)) {
        if (array->resolved_type.token == TOKEN_STRING || array->resolved_type.token == TOKEN_TYPE_STRING) {
            element = (KrtSourceType){.token = TOKEN_CHAR};
        } else {
            semantic_analyzer_add_error_at(analyzer, stmt, "Attempting to assign to non-array as array");
            return false;
        }
    }
    stmt->resolved_type = element;
    return semantic_check_storage_value(analyzer, value, element, false) &&
           pointer_assignable(analyzer, value, element, value->resolved_type);
}
static bool semantic_analyze_stmt_array_compound_assignment(SemanticAnalyzer* analyzer, ASTNode* stmt) {
    ASTNode* array = stmt->data.array_compound_assignment.array;
    ASTNode* index = stmt->data.array_compound_assignment.index;
    ASTNode* value = stmt->data.array_compound_assignment.value;
    bool array_ok = semantic_analyzer_analyze_expression(analyzer, array);
    bool index_ok = semantic_analyzer_analyze_expression(analyzer, index);
    bool value_ok = semantic_analyzer_analyze_expression(analyzer, value);
    if (!array_ok || !index_ok || !value_ok) {
        return false;
    }
    if (!semantic_check_array_index(analyzer, stmt, index) ||
        !semantic_validate_array_access(analyzer, stmt, array, index,
                                        "Attempting to compound assign to non-array as array")) {
        return false;
    }
    if (semantic_is_array_value(analyzer, value)) {
        return pointer_error(analyzer, stmt, "Compound assignment requires a scalar or array element");
    }
    KrtTokenType op = stmt->data.array_compound_assignment.operator;
    if (KrtSourceIsPointer(array->resolved_type) && !semantic_expression_is_array_container(analyzer, array)) {
        return analyze_pointer_index(analyzer, stmt, array, index, NULL) &&
               pointer_update_assignable(analyzer, stmt, stmt->resolved_type, value->resolved_type, op);
    }
    KrtSourceType element;
    if (!semantic_array_element_source_type(analyzer, array, &element)) {
        if (array->resolved_type.token == TOKEN_STRING || array->resolved_type.token == TOKEN_TYPE_STRING) {
            element = (KrtSourceType){.token = TOKEN_CHAR};
        } else {
            semantic_analyzer_add_error_at(analyzer, stmt, "Attempting to compound assign to non-array as array");
            return false;
        }
    }
    stmt->resolved_type = element;
    if (!KrtSourceIsPointer(element) && (element.token == TOKEN_STRING || element.token == TOKEN_TYPE_STRING)) {
        KrtTokenType value_type = value->resolved_type.token;
        bool string_value_ok = value_type == TOKEN_STRING || value_type == TOKEN_TYPE_STRING ||
                               value_type == TOKEN_NULL || value->type == AST_NULL;
        if (op != TOKEN_PLUS_ASSIGN) {
            semantic_analyzer_add_error_at(analyzer, stmt, "String values only support += concatenation");
            return false;
        }
        if (!string_value_ok) {
            semantic_analyzer_add_error_at(analyzer, stmt, "String concatenation requires another string or null");
            return false;
        }
        return true;
    }
    return pointer_update_assignable(analyzer, stmt, element, value->resolved_type, op);
}
static bool semantic_analyze_stmt_return_statement(SemanticAnalyzer* analyzer, ASTNode* stmt) {
    bool returns_void =
        analyzer->current_return_type.token == TOKEN_VOID && analyzer->current_return_type.pointer_depth == 0;
    if (stmt->data.return_stmt.value) {
        ASTNode* value = stmt->data.return_stmt.value;
        if (returns_void) {
            semantic_analyzer_add_error_at(analyzer, stmt, "Void function cannot return a value");
            return false;
        }
        return semantic_analyzer_analyze_expression(analyzer, value) &&
               semantic_check_storage_value(analyzer, value, analyzer->current_return_type,
                                            analyzer->current_return_type.is_array) &&
               pointer_assignable(analyzer, stmt, analyzer->current_return_type, value->resolved_type);
    }
    return returns_void || pointer_error(analyzer, stmt, "Non-void function must return a value");
}
/* A break inside a nested loop or switch belongs to that construct. */
static bool semantic_analyze_stmt_if_statement(SemanticAnalyzer* analyzer, ASTNode* stmt) {
    bool cond_ok = semantic_analyzer_analyze_expression(analyzer, stmt->data.if_stmt.condition);
    if (cond_ok && !semantic_require_bool_condition(analyzer, stmt, stmt->data.if_stmt.condition)) {
        return false;
    }
    if (!symbol_table_push_scope(analyzer->symbol_table)) {
        semantic_analyzer_add_error_at(analyzer, stmt, "Out of memory while entering if scope");
        return false;
    }
    ASTNode* pattern = stmt->data.if_stmt.condition;
    if (cond_ok && pattern->type == AST_IS_EXPRESSION && pattern->data.is_expr.binding_name) {
        SymbolEntry* hit =
            symbol_table_define(analyzer->symbol_table, pattern->data.is_expr.binding_name, SYMBOL_VARIABLE, 0, NULL);
        if (hit) {
            hit->source_type = pattern->declared_type;
            hit->value_type = KrtSourceStorage(hit->source_type);
        }
    }
    bool then_ok = semantic_analyzer_analyze_statement(analyzer, stmt->data.if_stmt.then_branch);
    symbol_table_pop_scope(analyzer->symbol_table);
    bool else_ok = true;
    if (stmt->data.if_stmt.else_branch) {
        if (!symbol_table_push_scope(analyzer->symbol_table)) {
            semantic_analyzer_add_error_at(analyzer, stmt, "Out of memory while entering else scope");
            return false;
        }
        else_ok = semantic_analyzer_analyze_statement(analyzer, stmt->data.if_stmt.else_branch);
        symbol_table_pop_scope(analyzer->symbol_table);
    }
    return cond_ok && then_ok && else_ok;
}
static bool semantic_analyze_stmt_while_statement(SemanticAnalyzer* analyzer, ASTNode* stmt) {
    bool cond_ok = semantic_analyzer_analyze_expression(analyzer, stmt->data.while_stmt.condition);
    if (cond_ok && !semantic_require_bool_condition(analyzer, stmt, stmt->data.while_stmt.condition)) {
        return false;
    }
    if (!symbol_table_push_scope(analyzer->symbol_table)) {
        semantic_analyzer_add_error_at(analyzer, stmt, "Out of memory while entering while scope");
        return false;
    }
    analyzer->breakable_depth++;
    analyzer->loop_depth++;
    bool body_ok = semantic_analyzer_analyze_statement(analyzer, stmt->data.while_stmt.body);
    analyzer->loop_depth--;
    analyzer->breakable_depth--;
    symbol_table_pop_scope(analyzer->symbol_table);
    return cond_ok && body_ok;
}
static bool semantic_analyze_stmt_for_statement(SemanticAnalyzer* analyzer, ASTNode* stmt) {
    if (!symbol_table_push_scope(analyzer->symbol_table)) {
        semantic_analyzer_add_error_at(analyzer, stmt, "Out of memory while entering for scope");
        return false;
    }
    bool init_ok = true;
    if (stmt->data.for_stmt.init) {
        init_ok = semantic_analyzer_analyze_statement(analyzer, stmt->data.for_stmt.init);
    }
    bool cond_ok = true;
    if (stmt->data.for_stmt.condition) {
        cond_ok = semantic_analyzer_analyze_expression(analyzer, stmt->data.for_stmt.condition);
        if (cond_ok && !semantic_require_bool_condition(analyzer, stmt, stmt->data.for_stmt.condition)) {
            cond_ok = false;
        }
    }
    bool increment_ok = true;
    if (stmt->data.for_stmt.increment) {
        if (stmt->data.for_stmt.increment->type == AST_ASSIGNMENT ||
            stmt->data.for_stmt.increment->type == AST_COMPOUND_ASSIGNMENT ||
            stmt->data.for_stmt.increment->type == AST_VARIABLE_DECLARATION ||
            stmt->data.for_stmt.increment->type == AST_STATIC_VARIABLE_DECLARATION ||
            stmt->data.for_stmt.increment->type == AST_BLOCK) {
            increment_ok = semantic_analyzer_analyze_statement(analyzer, stmt->data.for_stmt.increment);
        } else {
            increment_ok = semantic_analyzer_analyze_expression(analyzer, stmt->data.for_stmt.increment);
        }
    }
    analyzer->breakable_depth++;
    analyzer->loop_depth++;
    bool body_ok = semantic_analyzer_analyze_statement(analyzer, stmt->data.for_stmt.body);
    analyzer->loop_depth--;
    analyzer->breakable_depth--;
    symbol_table_pop_scope(analyzer->symbol_table);
    return init_ok && cond_ok && increment_ok && body_ok;
}
static bool semantic_analyze_stmt_foreach_statement(SemanticAnalyzer* analyzer, ASTNode* stmt) {
    if (!stmt->data.foreach_stmt.var_name) {
        semantic_analyzer_add_error(analyzer, "Foreach loop variable is missing its name");
        return false;
    }
    ASTNode* iterable = stmt->data.foreach_stmt.iterable;
    if (!iterable) {
        semantic_analyzer_add_error_at(analyzer, stmt, "Foreach loop is missing its iterable");
        return false;
    }
    if (!semantic_analyzer_analyze_expression(analyzer, iterable)) {
        return false;
    }
    KrtSourceType element = {0};
    bool is_string = iterable->resolved_type.token == TOKEN_STRING ||
                     iterable->resolved_type.token == TOKEN_TYPE_STRING || iterable->type == AST_STRING;
    bool is_array = semantic_expression_is_array_container(analyzer, iterable);
    if (is_string) {
        element = (KrtSourceType){.token = TOKEN_CHAR};
    } else if (is_array) {
        if (!semantic_array_element_source_type(analyzer, iterable, &element)) {
            element = (KrtSourceType){.token = iterable->resolved_type.token};
        }
    } else {
        semantic_analyzer_add_error_at(analyzer, stmt, "Foreach requires an array or string iterable");
        return false;
    }
    if (!symbol_table_push_scope(analyzer->symbol_table)) {
        semantic_analyzer_add_error_at(analyzer, stmt, "Out of memory while entering foreach scope");
        return false;
    }
    SymbolEntry* loop_var =
        symbol_table_define(analyzer->symbol_table, stmt->data.foreach_stmt.var_name, SYMBOL_VARIABLE, 0, NULL);
    if (!loop_var) {
        semantic_analyzer_add_error(analyzer, "Failed to define loop variable: %s", stmt->data.foreach_stmt.var_name);
        symbol_table_pop_scope(analyzer->symbol_table);
        return false;
    }
    loop_var->source_type = KrtSourceTypeClone(analyzer->type_arena, element);
    loop_var->source_type.is_array = false;
    loop_var->source_type.is_array_parameter = false;
    loop_var->source_type.is_ref = false;
    if (!loop_var->source_type.token) {
        loop_var->source_type.token = element.token;
    }
    loop_var->value_type = KrtSourceStorage(loop_var->source_type);
    loop_var->is_initialized = 1;
    loop_var->was_read = 0;
    if (loop_var->source_type.token == TOKEN_IDENTIFIER && loop_var->source_type.type_name &&
        !semantic_bind_class_name(analyzer, loop_var, loop_var->source_type.type_name)) {
        symbol_table_pop_scope(analyzer->symbol_table);
        return false;
    }
    analyzer->breakable_depth++;
    analyzer->loop_depth++;
    bool body_ok = semantic_analyzer_analyze_statement(analyzer, stmt->data.foreach_stmt.body);
    analyzer->loop_depth--;
    analyzer->breakable_depth--;
    symbol_table_pop_scope(analyzer->symbol_table);
    return body_ok;
}
static bool semantic_analyze_stmt_using_directive(SemanticAnalyzer* analyzer, ASTNode* stmt) {

    if (stmt->data.using_directive.path_length == 0) {
        semantic_analyzer_add_error(analyzer, "Using directive must have at least one namespace part");
        return false;
    }

    if (stmt->data.using_directive.is_alias) {
        if (!stmt->data.using_directive.alias) {
            semantic_analyzer_add_error(analyzer, "Using alias must have an alias name");
            return false;
        }
        for (int i = 0; i < stmt->data.using_directive.path_length; i++) {
            if (stmt->data.using_directive.namespace_path && stmt->data.using_directive.namespace_path[i] &&
                strcmp(stmt->data.using_directive.namespace_path[i], "*") == 0) {
                semantic_analyzer_add_error(analyzer, "Using alias cannot target a wildcard namespace");
                return false;
            }
        }
    }

    semantic_analyzer_add_using_directive(analyzer, stmt);

    return true;
}
static bool semantic_analyze_stmt_namespace_declaration(SemanticAnalyzer* analyzer, ASTNode* stmt) {
    const char* namespace_name = stmt->data.namespace_decl.name;

    SymbolEntry* ns_entry = symbol_table_lookup_current_scope(analyzer->symbol_table, namespace_name);
    SymbolTable* prev_table = analyzer->symbol_table;
    if (!ns_entry) {
        ns_entry = symbol_table_define(analyzer->symbol_table, namespace_name, SYMBOL_NAMESPACE, 0, NULL);
        if (ns_entry && !ns_entry->nested_table) {
            ns_entry->nested_table = symbol_table_create();
            if (ns_entry->nested_table) {
                ns_entry->nested_table->parent_table = prev_table;
            } else {
                semantic_analyzer_add_error(analyzer, "Failed to create namespace scope: %s", namespace_name);
                return false;
            }
        }
    } else if (ns_entry->type != SYMBOL_NAMESPACE) {
        semantic_analyzer_add_error(analyzer, "'%s' is already declared as a different symbol type", namespace_name);
        return false;
    }

    SymbolScope* prev_scope = analyzer->symbol_table->current_scope;
    if (ns_entry && ns_entry->nested_table) {

        analyzer->symbol_table = ns_entry->nested_table;
        analyzer->symbol_table->current_scope = ns_entry->nested_table->global_scope;
    }

    bool body_ok = true;
    ASTNode* body_node = stmt->data.namespace_decl.body;

    if (body_node) {
        if (body_node->type == AST_BLOCK) {
            for (int k = 0; k < body_node->data.block.statement_count; k++) {
                ASTNode* decl = body_node->data.block.statements[k];
                if (decl && decl->type == AST_ACCESS_MODIFIER) {
                    decl = decl->data.access_modifier.member;
                }
                if (decl && decl->type == AST_CLASS_DECLARATION) {
                    const char* class_name = decl->data.class_decl.name;
                    SymbolEntry* existing = symbol_table_lookup_current_scope(analyzer->symbol_table, class_name);
                    if (!existing) {
                        SymbolEntry* class_sym =
                            symbol_table_declare(analyzer->symbol_table, class_name, SYMBOL_CLASS, 0);
                        if (class_sym) {
                            class_sym->state = SYMBOL_FORWARD_REF;
                            class_sym->class_declaration = decl;
                            class_sym->nested_table = symbol_table_create();
                        }
                    }
                }
            }
            /* Reopening an existing namespace must still analyse its body;
             * only the predeclaration pass above is idempotent. */
            for (int k = 0; k < body_node->data.block.statement_count; k++) {
                ASTNode* decl = body_node->data.block.statements[k];
                if (!decl) {
                    continue;
                }
                if (!semantic_analyzer_analyze_statement(analyzer, decl)) {
                    body_ok = false;
                }
            }
        } else if (body_node->type == AST_ACCESS_MODIFIER) {
            ASTNode* inner_decl = body_node->data.access_modifier.member;
            if (inner_decl && inner_decl->type == AST_CLASS_DECLARATION) {
                const char* class_name = inner_decl->data.class_decl.name;
                SymbolEntry* existing = symbol_table_lookup_current_scope(analyzer->symbol_table, class_name);
                if (!existing) {
                    SymbolEntry* class_sym = symbol_table_declare(analyzer->symbol_table, class_name, SYMBOL_CLASS, 0);
                    if (class_sym) {
                        class_sym->state = SYMBOL_FORWARD_REF;
                        class_sym->class_declaration = inner_decl;
                        class_sym->nested_table = symbol_table_create();
                    }
                }
            }
            body_ok = semantic_analyzer_analyze_statement(analyzer, body_node);
        } else {
            body_ok = semantic_analyzer_analyze_statement(analyzer, body_node);
        }
    }

    analyzer->symbol_table = prev_table;
    analyzer->symbol_table->current_scope = prev_scope;

    return body_ok;
}
static bool semantic_analyze_stmt_class_declaration(SemanticAnalyzer* analyzer, ASTNode* stmt, int depth) {
    const char* class_name = stmt->data.class_decl.name;
    if (depth >= 64) {
        semantic_analyzer_add_error_at(analyzer, stmt, "Class hierarchy exceeds the supported depth for '%s'",
                                       class_name);
        return false;
    }

    SymbolEntry* existing = symbol_table_lookup_current_scope(analyzer->symbol_table, class_name);
    /* The predeclare pass legitimately leaves a SYMBOL_FORWARD_REF behind;
     * anything more than that is a real duplicate. */
    if (existing && existing->state != SYMBOL_FORWARD_REF) {
        if (existing->state == SYMBOL_DEFINED && existing->class_declaration == stmt) {
            return true;
        }
        semantic_analyzer_add_error_at(analyzer, stmt, "Class %s already declared", class_name);
        return false;
    }

    if (stmt->data.class_decl.template_params && stmt->data.class_decl.template_param_count > 0) {

        GenericParameter* params_list = NULL;
        for (int i = 0; i < stmt->data.class_decl.template_param_count; i++) {
            const char* tparam = stmt->data.class_decl.template_params[i];
            if (!tparam || !generics_add_parameter(&params_list, tparam)) {
                semantic_analyzer_add_error_at(analyzer, stmt, "Failed to add template parameter");
                generics_free_parameters(params_list);
                return false;
            }
        }

        if (!params_list) {
            semantic_analyzer_add_error_at(analyzer, stmt, "Failed to add any template parameter for %s", class_name);
            return false;
        }

        bool registered = generics_register_type(analyzer->generic_registry, class_name, params_list,
                                                 stmt->data.class_decl.template_param_count, stmt);
        if (!registered) {
            generics_free_parameters(params_list);
            semantic_analyzer_add_error_at(analyzer, stmt, "Failed to register template class %s", class_name);
            return false;
        }
    }

    SymbolEntry* class_sym = symbol_table_define(analyzer->symbol_table, class_name, SYMBOL_CLASS, 0, NULL);
    if (!class_sym) {
        semantic_analyzer_add_error_at(analyzer, stmt, "Failed to define class %s", class_name);
        return false;
    }
    class_sym->class_declaration = stmt;
    class_sym->declaration_kind = stmt->data.class_decl.declaration_kind;
    const char* base = semantic_qualified_name(analyzer, stmt->data.class_decl.base_class);
    if (base) {
        if (semantic_class_derives_from(analyzer, base, class_name)) {
            semantic_analyzer_add_error_at(analyzer, stmt, "Cyclic class hierarchy for '%s'", class_name);
            return false;
        }
        if (!semantic_set_resolved_name(&class_sym->base_class_name, base)) {
            semantic_analyzer_add_error(analyzer, "Out of memory while resolving a base class");
            return false;
        }
        SymbolEntry* parent = semantic_lookup_qualified_class(analyzer, base);
        if (!parent && strcmp(base, "object") && semantic_try_lazy_import_class(analyzer, base)) {
            parent = semantic_lookup_qualified_class(analyzer, base);
        }
        if (!parent && strcmp(base, "object")) {
            semantic_analyzer_add_error_at(analyzer, stmt, "Unknown base class '%s'", base);
            return false;
        }
        if (parent && parent->state == SYMBOL_FORWARD_REF && parent->class_declaration &&
            !semantic_analyze_stmt_class_declaration(analyzer, parent->class_declaration, depth + 1)) {
            return false;
        }
    }

    SymbolTable* prev_table = analyzer->symbol_table;
    if (!class_sym->nested_table) {
        class_sym->nested_table = symbol_table_create();
    }
    if (!class_sym->nested_table) {
        semantic_analyzer_add_error_at(analyzer, stmt, "Failed to create class scope");
        return false;
    }
    class_sym->nested_table->parent_table = prev_table;

    analyzer->symbol_table = class_sym->nested_table;

    if (!analyzer->symbol_table->current_scope) {
        if (!symbol_table_push_scope(analyzer->symbol_table)) {
            semantic_analyzer_add_error_at(analyzer, stmt, "Out of memory while entering class scope");
            analyzer->symbol_table = prev_table;
            return false;
        }
    }

    SymbolEntry* self_class_symbol = symbol_table_define(analyzer->symbol_table, class_name, SYMBOL_CLASS, 0, NULL);
    if (self_class_symbol) {
        self_class_symbol->nested_table = class_sym->nested_table;
        if (!semantic_set_resolved_name(&self_class_symbol->base_class_name, class_sym->base_class_name)) {
            semantic_analyzer_add_error(analyzer, "Out of memory while resolving a base class");
            analyzer->symbol_table = prev_table;
            return false;
        }
    }

    if (!semantic_analyzer_push_class_context(analyzer, class_name)) {
        semantic_analyzer_add_error_at(analyzer, stmt, "Failed to push class context: %s", class_name);
        analyzer->symbol_table = prev_table;
        return false;
    }

    bool body_ok = true;
    ASTNode* body_node = stmt->data.class_decl.body;

    if (body_node && body_node->type == AST_BLOCK) {
        for (int i = 0; i < body_node->data.block.statement_count; i++) {
            ASTNode* member = body_node->data.block.statements[i];
            if (!member) {
                continue;
            }
            KrtTokenType member_access = TOKEN_PUBLIC;
            if (member->type == AST_ACCESS_MODIFIER) {
                member_access = member->data.access_modifier.access_modifier;
                member = member->data.access_modifier.member;
                if (!member) {
                    continue;
                }
            } else if (member->type == AST_STATIC_FUNCTION_DECLARATION) {
                member_access = member->data.static_function_decl.access;
            } else if (member->type == AST_FUNCTION_DECLARATION) {
                member_access = member->data.function_decl.access;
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

            const char* ns_path[2] = {class_name, NULL};
            char* key = name_mangle_function(ns_path, mname, ptypes, pcount);
            if (!key) {
                semantic_analyzer_add_error_at(analyzer, member, "Failed to mangle method %s", mname);
                body_ok = false;
                continue;
            }
            SymbolEntry* existing_m = symbol_table_lookup_current_scope(analyzer->symbol_table, key);
            if (!existing_m) {
                SymbolEntry* m_sym = symbol_table_define(analyzer->symbol_table, key, SYMBOL_FUNCTION, 0, NULL);
                if (m_sym) {
                    m_sym->state = SYMBOL_DECLARED;
                    m_sym->access = member_access;
                    m_sym->is_instance_method = member->type == AST_FUNCTION_DECLARATION;
                    m_sym->value_type = m_sym->is_instance_method ? member->data.function_decl.return_type
                                                                  : member->data.static_function_decl.return_type;
                    m_sym->source_type = KrtSourceTypeClone(
                        analyzer->type_arena, (KrtSourceType){.token = TOKEN_FN, .function = member->function_type});
                }
            }
            KRT_FREE(key);
        }
    }

    if (body_node && body_node->type == AST_BLOCK) {
        for (int i = 0; i < body_node->data.block.statement_count; i++) {
            ASTNode* member = body_node->data.block.statements[i];

            if (!member) {
                continue;
            }

            if (member->type == AST_ACCESS_MODIFIER) {
                member = member->data.access_modifier.member;
                if (!member) {
                    continue;
                }
            }

            bool member_ok = semantic_analyzer_analyze_statement(analyzer, member);
            body_ok = member_ok && body_ok;
        }
    } else if (body_node) {
        body_ok = semantic_analyzer_analyze_statement(analyzer, body_node);
    }

    semantic_analyzer_pop_class_context(analyzer);

    analyzer->symbol_table = prev_table;

    return body_ok;
}
static bool semantic_analyze_stmt_switch_statement(SemanticAnalyzer* analyzer, ASTNode* stmt) {
    ASTNode* switch_expr = stmt->data.switch_stmt.expression;
    bool cond_ok = semantic_analyzer_analyze_expression(analyzer, switch_expr);
    KrtSourceType switch_type = switch_expr ? switch_expr->resolved_type : (KrtSourceType){0};
    bool cases_ok = true;
    int case_count = stmt->data.switch_stmt.case_count;
    long* case_values = NULL;
    bool* case_has = NULL;
    if (case_count > 0) {
        case_values = (long*)KRT_MALLOC(sizeof(long) * (size_t)case_count);
        case_has = (bool*)KRT_MALLOC(sizeof(bool) * (size_t)case_count);
        if (!case_values || !case_has) {
            KRT_FREE(case_values);
            KRT_FREE(case_has);
            semantic_analyzer_add_error(analyzer, "Out of memory while analysing switch cases");
            return false;
        }
        for (int i = 0; i < case_count; i++) {
            case_has[i] = false;
        }
    }
    analyzer->breakable_depth++;
    for (int i = 0; i < case_count && cases_ok; i++) {
        ASTNode* clause = stmt->data.switch_stmt.cases[i];
        if (!clause) {
            semantic_analyzer_add_error_at(analyzer, stmt, "Switch case clause is missing");
            cases_ok = false;
            continue;
        }
        ASTNode* value = clause->data.case_clause.value;
        if (!value) {
            semantic_analyzer_add_error_at(analyzer, clause, "Switch case value is missing");
            cases_ok = false;
            continue;
        }
        if (!semantic_analyzer_analyze_expression(analyzer, value)) {
            cases_ok = false;
            continue;
        }
        KrtSourceType value_type = value->resolved_type;
        if (value_type.token == TOKEN_FLOAT32 || value_type.token == TOKEN_FLOAT64) {
            semantic_analyzer_add_error_at(analyzer, value, "Switch case value must be an integer constant expression");
            cases_ok = false;
            continue;
        }
        long constant = 0;
        if (!semantic_try_constant_int_ext(analyzer, value, &constant)) {
            if (semantic_constant_int_out_of_range(value)) {
                semantic_analyzer_add_error_at(analyzer, value, "Switch case value is out of range");
            } else {
                semantic_analyzer_add_error_at(analyzer, value, "Switch case value must be a constant expression");
            }
            cases_ok = false;
            continue;
        }
        if (switch_type.token && !semantic_types_compatible(analyzer, switch_type, value_type)) {
            semantic_analyzer_add_error_at(analyzer, value,
                                           "Switch case type is incompatible with the switch expression");
            cases_ok = false;
            continue;
        }
        for (int j = 0; j < i; j++) {
            if (case_has[j] && case_values[j] == constant) {
                semantic_analyzer_add_error_at(analyzer, value, "Duplicate switch case value");
                cases_ok = false;
                break;
            }
        }
        if (!cases_ok) {
            continue;
        }
        case_values[i] = constant;
        case_has[i] = true;
        if (!semantic_analyzer_analyze_statement(analyzer, clause)) {
            cases_ok = false;
        }
    }
    KRT_FREE(case_values);
    KRT_FREE(case_has);
    bool default_ok = true;
    if (stmt->data.switch_stmt.default_case) {
        default_ok = semantic_analyzer_analyze_statement(analyzer, stmt->data.switch_stmt.default_case);
    }
    analyzer->breakable_depth--;
    return cond_ok && cases_ok && default_ok;
}
static bool semantic_analyze_stmt_case_clause(SemanticAnalyzer* analyzer, ASTNode* stmt) {
    if (!symbol_table_push_scope(analyzer->symbol_table)) {
        semantic_analyzer_add_error_at(analyzer, stmt, "Out of memory while entering case scope");
        return false;
    }
    bool value_ok = semantic_analyzer_analyze_expression(analyzer, stmt->data.case_clause.value);
    bool stmts_ok = true;

    for (int i = 0; i < stmt->data.case_clause.statement_count && stmts_ok; i++) {
        stmts_ok = semantic_analyzer_analyze_statement(analyzer, stmt->data.case_clause.statements[i]);
    }
    symbol_table_pop_scope(analyzer->symbol_table);
    return value_ok && stmts_ok;
}
static bool semantic_analyze_stmt_default_clause(SemanticAnalyzer* analyzer, ASTNode* stmt) {
    if (!symbol_table_push_scope(analyzer->symbol_table)) {
        semantic_analyzer_add_error_at(analyzer, stmt, "Out of memory while entering default scope");
        return false;
    }
    bool stmts_ok = true;

    for (int i = 0; i < stmt->data.default_clause.statement_count && stmts_ok; i++) {
        stmts_ok = semantic_analyzer_analyze_statement(analyzer, stmt->data.default_clause.statements[i]);
    }
    symbol_table_pop_scope(analyzer->symbol_table);
    return stmts_ok;
}
static bool semantic_analyze_stmt_print_statement(SemanticAnalyzer* analyzer, ASTNode* stmt) {
    bool all_ok = true;
    for (int i = 0; i < stmt->data.print_stmt.value_count; i++) {
        if (!semantic_analyzer_analyze_expression(analyzer, stmt->data.print_stmt.values[i])) {
            all_ok = false;
        }
    }
    return all_ok;
}
static bool semantic_analyze_stmt_unsafe_call(SemanticAnalyzer* analyzer, ASTNode* stmt) {
    int old_mode = analyzer->is_unsafe_mode, old_mem = analyzer->unsafe_mem;
    analyzer->is_unsafe_mode = 1;
    for (int i = 0; i < stmt->data.unsafe_call.permission_count; i++) {
        if (stmt->data.unsafe_call.permissions[i] && strcmp(stmt->data.unsafe_call.permissions[i], "krt.mem") == 0) {
            analyzer->unsafe_mem = 1;
        }
    }
    bool result = stmt->data.unsafe_call.is_block
                      ? semantic_analyzer_analyze_statement(analyzer, stmt->data.unsafe_call.expression)
                      : semantic_analyzer_analyze_expression(analyzer, stmt->data.unsafe_call.expression);
    analyzer->is_unsafe_mode = old_mode;
    analyzer->unsafe_mem = old_mem;
    return result;
}
static bool semantic_analyze_stmt_function_declaration(SemanticAnalyzer* analyzer, ASTNode* stmt) {
    /* Single implementation: see semantic_analyzer_analyze_function. */
    return semantic_analyzer_analyze_function(analyzer, stmt).success;
}
static bool semantic_analyze_stmt_static_function_declaration(SemanticAnalyzer* analyzer, ASTNode* stmt) {
    /* Single implementation: see semantic_analyzer_analyze_function. */
    return semantic_analyzer_analyze_function(analyzer, stmt).success;
}
/* Like guarantees_return, but also covers break/continue. */
static bool semantic_statement_terminates(ASTNode* stmt) {
    if (!stmt) {
        return false;
    }
    if (stmt->type == AST_BREAK_STATEMENT || stmt->type == AST_CONTINUE_STATEMENT) {
        return true;
    }
    if (stmt->type == AST_THROW_STATEMENT) {
        return false;
    }
    return semantic_statement_guarantees_return(stmt);
}

static bool semantic_check_uninitialized_locals(SemanticAnalyzer* analyzer, SymbolScope* scope, ASTNode* node) {
    bool ok = true;
    for (SymbolEntry* local = scope ? scope->symbols : NULL; local; local = local->scope_next) {
        if (local->type == SYMBOL_VARIABLE && !local->is_initialized && local->was_read) {
            semantic_analyzer_add_error_at(analyzer, node, "Variable '%s' is read before it is assigned", local->name);
            ok = false;
        }
    }
    return ok;
}

static bool semantic_analyze_stmt_block(SemanticAnalyzer* analyzer, ASTNode* stmt) {
    if (!symbol_table_push_scope(analyzer->symbol_table)) {
        semantic_analyzer_add_error_at(analyzer, stmt, "Out of memory while entering block scope");
        return false;
    }
    bool overall_result = true;
    for (int i = 0; i < stmt->data.block.statement_count; i++) {
        ASTNode* current_stmt = stmt->data.block.statements[i];
        bool stmt_result = semantic_analyzer_analyze_statement(analyzer, current_stmt);
        if (!stmt_result) {
            overall_result = false;
        }
        if (i + 1 < stmt->data.block.statement_count && semantic_statement_terminates(current_stmt)) {
            semantic_analyzer_add_error_at(analyzer, stmt->data.block.statements[i + 1],
                                           "Unreachable code after a statement that always exits");
            overall_result = false;
        }
    }
    /* Locals of this block disappear at the pop, so check them here. */
    if (!semantic_check_uninitialized_locals(analyzer, analyzer->symbol_table->current_scope, stmt)) {
        overall_result = false;
    }
    symbol_table_pop_scope(analyzer->symbol_table);
    return overall_result;
}
static bool semantic_analyze_stmt_point_block(SemanticAnalyzer* analyzer, ASTNode* stmt) {
    analyzer->point_depth++;
    bool result = semantic_analyzer_analyze_statement(analyzer, stmt->data.point_block.body);
    analyzer->point_depth--;
    return result;
}

/* Registers a delegate name as a function type.  Shared by the pre-pass that
 * makes signatures visible and by the statement itself. */
static bool semantic_declare_delegate(SemanticAnalyzer* analyzer, ASTNode* stmt) {
    const char* name = stmt->data.delegate_decl.name;
    if (!name) {
        semantic_analyzer_add_error_at(analyzer, stmt, "Delegate declaration is missing its name");
        return false;
    }
    int parameter_count = stmt->data.delegate_decl.parameter_count;
    SymbolEntry* entry = symbol_table_lookup(analyzer->symbol_table, name);
    if (entry) {
        if (!entry->source_type.function) {
            semantic_analyzer_add_error_at(analyzer, stmt, "Symbol '%s' is already declared as a different kind", name);
            return false;
        }
        KrtFunctionType* existing = entry->source_type.function;
        bool same = existing->parameter_count == parameter_count &&
                    existing->result.token == stmt->data.delegate_decl.return_type;
        for (int i = 0; same && i < parameter_count; i++) {
            same = existing->parameters && existing->parameters[i].token == stmt->data.delegate_decl.parameter_types[i];
        }
        if (!same) {
            semantic_analyzer_add_error_at(analyzer, stmt, "Delegate '%s' redeclared with a different signature", name);
            return false;
        }
        return true;
    }
    KrtFunctionType* fn = KrtArenaAlloc(analyzer->type_arena, sizeof(*fn));
    if (!fn) {
        semantic_analyzer_add_error(analyzer, "Out of memory while declaring a delegate");
        return false;
    }
    fn->result = (KrtSourceType){.token = stmt->data.delegate_decl.return_type};
    fn->parameter_count = parameter_count;
    fn->parameters = NULL;
    if (parameter_count > 0) {
        fn->parameters = KrtArenaAlloc(analyzer->type_arena, sizeof(KrtSourceType) * (size_t)parameter_count);
        if (!fn->parameters) {
            semantic_analyzer_add_error(analyzer, "Out of memory while declaring a delegate");
            return false;
        }
        for (int i = 0; i < parameter_count; i++) {
            fn->parameters[i] = (KrtSourceType){.token = stmt->data.delegate_decl.parameter_types[i]};
        }
    }
    entry = symbol_table_define(analyzer->symbol_table, name, SYMBOL_CLASS, 0, NULL);
    if (!entry) {
        semantic_analyzer_add_error(analyzer, "Failed to declare delegate %s", name);
        return false;
    }
    entry->source_type = (KrtSourceType){.token = TOKEN_FN, .function = fn};
    return true;
}

bool semantic_analyzer_analyze_statement(SemanticAnalyzer* analyzer, ASTNode* stmt) {
    if (!analyzer || !stmt) {
        return false;
    }

    switch (stmt->type) {
    case AST_VARIABLE_DECLARATION:
        return semantic_analyzer_analyze_variable_decl(analyzer, stmt);

    case AST_STATIC_VARIABLE_DECLARATION:
        return semantic_analyzer_analyze_static_variable_decl(analyzer, stmt);

    case AST_ASSIGNMENT:
        return semantic_analyze_stmt_assignment(analyzer, stmt);
    case AST_COMPOUND_ASSIGNMENT:
        return semantic_analyze_stmt_compound_assignment(analyzer, stmt);
    case AST_ARRAY_ASSIGNMENT:
        return semantic_analyze_stmt_array_assignment(analyzer, stmt);
    case AST_ARRAY_COMPOUND_ASSIGNMENT:
        return semantic_analyze_stmt_array_compound_assignment(analyzer, stmt);
    case AST_RETURN_STATEMENT:
        return semantic_analyze_stmt_return_statement(analyzer, stmt);
    case AST_DELETE_STATEMENT: {
        ASTNode* value = stmt->data.delete_stmt.value;
        if (!value || !semantic_analyzer_analyze_expression(analyzer, value)) {
            return false;
        }
        if (semantic_expression_is_stackalloc(analyzer, value)) {
            semantic_analyzer_add_error_at(analyzer, stmt,
                                           "delete cannot be applied to a stackalloc buffer or an alias of one");
            return false;
        }
        KrtSourceType type = value->resolved_type;
        if (value->type == AST_NULL || semantic_array_element_type(analyzer, value) != TOKEN_EOF ||
            (type.token == TOKEN_IDENTIFIER && !KrtSourceIsPointer(type) && type.type_name &&
             semantic_analyzer_lookup_class(analyzer, type.type_name))) {
            return true;
        }
        semantic_analyzer_add_error_at(analyzer, stmt, "delete requires a heap object or array");
        return false;
    }
    case AST_IF_STATEMENT:
        return semantic_analyze_stmt_if_statement(analyzer, stmt);
    case AST_DO_WHILE_STATEMENT: {
        analyzer->breakable_depth++;
        analyzer->loop_depth++;
        bool body_ok = semantic_analyzer_analyze_statement(analyzer, stmt->data.do_while_stmt.body);
        analyzer->loop_depth--;
        analyzer->breakable_depth--;
        bool condition_ok = semantic_analyzer_analyze_expression(analyzer, stmt->data.do_while_stmt.condition);
        if (condition_ok && !semantic_require_bool_condition(analyzer, stmt, stmt->data.do_while_stmt.condition)) {
            condition_ok = false;
        }
        return body_ok && condition_ok;
    }
    case AST_DELEGATE_DECLARATION:
        return semantic_declare_delegate(analyzer, stmt);

    case AST_FIXED_STATEMENT: {
        if (!semantic_analyzer_analyze_expression(analyzer, stmt->data.fixed_statement.expression)) {
            return false;
        }
        const char* fixed_name = stmt->data.fixed_statement.variable_name;
        if (!fixed_name) {
            return semantic_analyzer_analyze_statement(analyzer, stmt->data.fixed_statement.body);
        }
        if (!symbol_table_push_scope(analyzer->symbol_table)) {
            semantic_analyzer_add_error_at(analyzer, stmt, "Out of memory while entering fixed scope");
            return false;
        }
        SymbolEntry* fixed_var = symbol_table_define(analyzer->symbol_table, fixed_name, SYMBOL_VARIABLE, 0, NULL);
        if (!fixed_var) {
            semantic_analyzer_add_error_at(analyzer, stmt, "Failed to declare fixed variable: %s", fixed_name);
            symbol_table_pop_scope(analyzer->symbol_table);
            return false;
        }
        KrtSourceType fixed_type = stmt->declared_type;
        if (!fixed_type.token) {
            fixed_type = stmt->data.fixed_statement.expression->resolved_type;
        }
        fixed_var->source_type = KrtSourceTypeClone(analyzer->type_arena, fixed_type);
        fixed_var->value_type = KrtSourceStorage(fixed_var->source_type);
        fixed_var->is_initialized = 1;
        fixed_var->was_read = 0;
        if (fixed_var->source_type.token == TOKEN_IDENTIFIER && fixed_var->source_type.type_name &&
            !semantic_bind_class_name(analyzer, fixed_var, fixed_var->source_type.type_name)) {
            symbol_table_pop_scope(analyzer->symbol_table);
            return false;
        }
        bool fixed_ok = semantic_analyzer_analyze_statement(analyzer, stmt->data.fixed_statement.body);
        symbol_table_pop_scope(analyzer->symbol_table);
        return fixed_ok;
    }

    case AST_WHILE_STATEMENT:
        return semantic_analyze_stmt_while_statement(analyzer, stmt);
    case AST_FOR_STATEMENT:
        return semantic_analyze_stmt_for_statement(analyzer, stmt);
    case AST_FOREACH_STATEMENT:
        return semantic_analyze_stmt_foreach_statement(analyzer, stmt);
    case AST_USING_DIRECTIVE:
        return semantic_analyze_stmt_using_directive(analyzer, stmt);
    case AST_NAMESPACE_DECLARATION:
        return semantic_analyze_stmt_namespace_declaration(analyzer, stmt);
    case AST_CLASS_DECLARATION:
        return semantic_analyze_stmt_class_declaration(analyzer, stmt, 0);
    case AST_SWITCH_STATEMENT:
        return semantic_analyze_stmt_switch_statement(analyzer, stmt);
    case AST_CASE_CLAUSE:
        return semantic_analyze_stmt_case_clause(analyzer, stmt);
    case AST_DEFAULT_CLAUSE:
        return semantic_analyze_stmt_default_clause(analyzer, stmt);
    case AST_BREAK_STATEMENT:
        if (!analyzer->breakable_depth) {
            semantic_analyzer_add_error_at(analyzer, stmt, "break is only valid inside a loop or switch");
            return false;
        }
        return true;
    case AST_CONTINUE_STATEMENT:
        if (!analyzer->loop_depth) {
            semantic_analyzer_add_error_at(analyzer, stmt, "continue is only valid inside a loop");
            return false;
        }
        return true;

    case AST_PRINT_STATEMENT:
        return semantic_analyze_stmt_print_statement(analyzer, stmt);
    case AST_UNSAFE_CALL:
        return semantic_analyze_stmt_unsafe_call(analyzer, stmt);
    case AST_FUNCTION_DECLARATION:
        return semantic_analyze_stmt_function_declaration(analyzer, stmt);
    case AST_STATIC_FUNCTION_DECLARATION:
        return semantic_analyze_stmt_static_function_declaration(analyzer, stmt);
    case AST_BLOCK:
        return semantic_analyze_stmt_block(analyzer, stmt);
    case AST_POINT_BLOCK:
        return semantic_analyze_stmt_point_block(analyzer, stmt);
    case AST_POINTER_ASSIGNMENT:
    case AST_POINTER_DEREFERENCE:
    case AST_ADDRESS_OF:
    case AST_STACKALLOC_EXPRESSION:
    case AST_BINARY_OPERATION:
    case AST_UNARY_OPERATION:
    case AST_TERNARY_OPERATION:
    case AST_CALL:
    case AST_IDENTIFIER:
    case AST_NUMBER:
    case AST_STRING:
    case AST_BOOLEAN:

        return semantic_analyzer_analyze_expression(analyzer, stmt);

    case AST_TRY_STATEMENT: {
        bool ok = true;
        if (stmt->data.try_stmt.try_block) {
            ok = semantic_analyzer_analyze_statement(analyzer, stmt->data.try_stmt.try_block);
        }
        for (int i = 0; i < stmt->data.try_stmt.catch_clause_count; i++) {
            ASTNode* clause = stmt->data.try_stmt.catch_clauses ? stmt->data.try_stmt.catch_clauses[i] : NULL;
            if (!clause) {
                continue;
            }
            const char* exception_type = clause->data.catch_clause.exception_type;
            KrtTokenType scalar_type = TOKEN_EOF;
            SymbolEntry* exception_class = NULL;
            if (exception_type && exception_type[0]) {
                scalar_type = KrtTokenFromTypeName(exception_type);
                if (scalar_type == TOKEN_EOF) {
                    exception_class = semantic_analyzer_lookup_with_usings(analyzer, exception_type);
                    if (!exception_class && !strcmp(exception_type, "Exception") && analyzer->libs_path) {
                        char path[PATH_MAX];
                        int length = snprintf(path, sizeof(path), "%s/System/Exception.krt", analyzer->libs_path);
                        if (length > 0 && (size_t)length < sizeof(path) && access(path, F_OK) == 0) {
                            if (!import_krt_file(analyzer, path)) {
                                ok = false;
                                continue;
                            }
                            exception_class = semantic_analyzer_lookup_class(analyzer, exception_type);
                        }
                    }
                    if (!exception_class) {
                        semantic_try_lazy_import_class(analyzer, exception_type);
                        exception_class = semantic_analyzer_lookup_class(analyzer, exception_type);
                    }
                    if (!exception_class) {
                        semantic_analyzer_add_error_at(analyzer, clause, "Unknown catch type '%s'", exception_type);
                        ok = false;
                    } else if (exception_class->type != SYMBOL_CLASS) {
                        semantic_analyzer_add_error_at(analyzer, clause, "Catch type '%s' is not a class",
                                                       exception_type);
                        ok = false;
                    }
                }
            }
            if (!symbol_table_push_scope(analyzer->symbol_table)) {
                semantic_analyzer_add_error_at(analyzer, clause, "Out of memory while entering catch scope");
                ok = false;
                continue;
            }
            if (clause->data.catch_clause.exception_var) {
                SymbolEntry* catch_var = symbol_table_define(
                    analyzer->symbol_table, clause->data.catch_clause.exception_var, SYMBOL_VARIABLE, 0, NULL);
                if (!catch_var) {
                    semantic_analyzer_add_error(analyzer, "Failed to define catch variable: %s",
                                                clause->data.catch_clause.exception_var);
                    symbol_table_pop_scope(analyzer->symbol_table);
                    ok = false;
                    continue;
                }
                catch_var->is_initialized = 1;
                catch_var->was_read = 0;
                if (exception_class && exception_class->type == SYMBOL_CLASS) {
                    catch_var->source_type = KrtSourceTypeClone(
                        analyzer->type_arena,
                        (KrtSourceType){.token = TOKEN_IDENTIFIER, .type_name = (char*)exception_class->name});
                    catch_var->value_type = TOKEN_IDENTIFIER;
                    if (!semantic_bind_class_name(analyzer, catch_var, exception_class->name)) {
                        ok = false;
                    }
                } else if (scalar_type != TOKEN_EOF) {
                    catch_var->source_type =
                        KrtSourceTypeClone(analyzer->type_arena, (KrtSourceType){.token = scalar_type});
                    catch_var->value_type = scalar_type;
                } else if (!exception_type || !exception_type[0] || !strcmp(exception_type, "object")) {
                    catch_var->source_type =
                        KrtSourceTypeClone(analyzer->type_arena, (KrtSourceType){.token = TOKEN_OBJECT});
                    catch_var->value_type = TOKEN_OBJECT;
                }
            }
            if (clause->data.catch_clause.catch_block) {
                analyzer->catch_depth++;
                ok = semantic_analyzer_analyze_statement(analyzer, clause->data.catch_clause.catch_block) && ok;
                analyzer->catch_depth--;
            }
            symbol_table_pop_scope(analyzer->symbol_table);
        }
        if (stmt->data.try_stmt.finally_clause &&
            stmt->data.try_stmt.finally_clause->data.finally_clause.finally_block) {
            ok = semantic_analyzer_analyze_statement(
                     analyzer, stmt->data.try_stmt.finally_clause->data.finally_clause.finally_block) &&
                 ok;
        }
        return ok;
    }
    case AST_THROW_STATEMENT: {
        ASTNode* exception_expr = stmt->data.throw_stmt.exception_expr;
        if (!exception_expr) {
            if (analyzer->catch_depth <= 0) {
                semantic_analyzer_add_error_at(analyzer, stmt, "Rethrow is only valid inside a catch block");
                return false;
            }
            return true;
        }
        if (!semantic_analyzer_analyze_expression(analyzer, exception_expr)) {
            return false;
        }
        KrtSourceType thrown = exception_expr->resolved_type;
        if (exception_expr->type == AST_NULL || thrown.token == TOKEN_NULL) {
            semantic_analyzer_add_error_at(analyzer, stmt, "Cannot throw null");
            return false;
        }
        if (thrown.token == TOKEN_VOID && thrown.pointer_depth == 0) {
            semantic_analyzer_add_error_at(analyzer, stmt, "Cannot throw a void value");
            return false;
        }
        if (KrtSourceIsPointer(thrown) && !thrown.is_array) {
            semantic_analyzer_add_error_at(analyzer, stmt, "Cannot throw a pointer value");
            return false;
        }
        if (thrown.token == TOKEN_IDENTIFIER && thrown.type_name &&
            !semantic_analyzer_lookup_class(analyzer, thrown.type_name)) {
            semantic_analyzer_add_error_at(analyzer, stmt, "Unknown exception type: %s", thrown.type_name);
            return false;
        }
        return true;
    }

    default:
        semantic_analyzer_add_error_at(analyzer, stmt, "Unsupported statement type %d", (int)stmt->type);
        return false;
    }
}

FunctionAnalysisResult semantic_analyzer_analyze_function(SemanticAnalyzer* analyzer, ASTNode* function_node) {
    FunctionAnalysisResult result = {0};
    result.success = false;

    if (!analyzer || !function_node ||
        (function_node->type != AST_FUNCTION_DECLARATION && function_node->type != AST_STATIC_FUNCTION_DECLARATION)) {
        if (analyzer) {
            semantic_analyzer_add_error(analyzer, "Invalid function node for analysis");
        }
        return result;
    }

    const char* func_name = (function_node->type == AST_FUNCTION_DECLARATION)
                                ? function_node->data.function_decl.name
                                : function_node->data.static_function_decl.name;
    const char* current_class = semantic_analyzer_get_current_class_context(analyzer);
    char* mangled_name = NULL;
    const char* symbol_name = func_name;
    if (current_class) {
        const char* ns_path[2] = {current_class, NULL};
        int decl_param_count = (function_node->type == AST_FUNCTION_DECLARATION)
                                   ? function_node->data.function_decl.parameter_count
                                   : function_node->data.static_function_decl.parameter_count;
        const KrtTokenType* decl_param_types = (function_node->type == AST_FUNCTION_DECLARATION)
                                                   ? function_node->data.function_decl.parameter_types
                                                   : function_node->data.static_function_decl.parameter_types;
        mangled_name = name_mangle_function(ns_path, func_name, decl_param_types, decl_param_count);
        if (!mangled_name) {
            semantic_analyzer_add_error_at(analyzer, function_node, "Failed to mangle method %s", func_name);
            return result;
        }
        symbol_name = mangled_name;
    }

    SymbolEntry* existing = symbol_table_lookup_current_scope(analyzer->symbol_table, symbol_name);
    if (!existing) {
        existing = symbol_table_lookup(analyzer->symbol_table, symbol_name);
    }
    if (existing && existing->state == SYMBOL_DEFINED) {
        semantic_analyzer_add_error_at(analyzer, function_node, "Function %s already defined", func_name);
        KRT_FREE(mangled_name);
        return result;
    }

    SymbolEntry* func_symbol;
    if (existing && existing->type == SYMBOL_FUNCTION && existing->state != SYMBOL_DEFINED) {
        func_symbol = existing;
    } else {
        func_symbol = symbol_table_define(analyzer->symbol_table, symbol_name, SYMBOL_FUNCTION, 0, NULL);
        if (!func_symbol) {
            semantic_analyzer_add_error_at(analyzer, function_node, "Failed to define function %s", func_name);
            KRT_FREE(mangled_name);
            return result;
        }
    }
    func_symbol->access = (function_node->type == AST_FUNCTION_DECLARATION)
                              ? function_node->data.function_decl.access
                              : function_node->data.static_function_decl.access;
    func_symbol->source_type = KrtSourceTypeClone(
        analyzer->type_arena, (KrtSourceType){.token = TOKEN_FN, .function = function_node->function_type});
    func_symbol->value_type = function_node->data.function_decl.return_type;

    ASTNode* body = (function_node->type == AST_FUNCTION_DECLARATION) ? function_node->data.function_decl.body
                                                                      : function_node->data.static_function_decl.body;
    int param_count = (function_node->type == AST_FUNCTION_DECLARATION)
                          ? function_node->data.function_decl.parameter_count
                          : function_node->data.static_function_decl.parameter_count;
    if (!body) {
        result.success = true;
        result.param_count = param_count;
        result.function_symbol = func_symbol;
        KRT_FREE(mangled_name);
        return result;
    }
    func_symbol->state = SYMBOL_DEFINED;
    if (analyzer->symbol_table == analyzer->global_symbol_table && !current_class && strcmp(func_name, "main") == 0) {
        if (analyzer->has_entry_point) {
            semantic_analyzer_add_error_at(analyzer, function_node, "Multiple entry points named 'main'");
            KRT_FREE(mangled_name);
            return result;
        }
        char* entry_name = KRT_STRDUP(func_name);
        if (!entry_name) {
            semantic_analyzer_add_error_at(analyzer, function_node, "Out of memory while recording entry point");
            KRT_FREE(mangled_name);
            return result;
        }
        analyzer->has_entry_point = true;
        analyzer->entry_point_name = entry_name;
        func_symbol->is_entry_point = true;
    }

    if (!symbol_table_push_scope(analyzer->symbol_table)) {
        semantic_analyzer_add_error_at(analyzer, function_node, "Out of memory while entering function scope");
        KRT_FREE(mangled_name);
        return result;
    }
    if (function_node->type == AST_FUNCTION_DECLARATION && current_class) {
        SymbolEntry* this_symbol = symbol_table_define(analyzer->symbol_table, "this", SYMBOL_VARIABLE, 0, NULL);
        if (this_symbol) {
            this_symbol->source_type = KrtSourceTypeClone(
                analyzer->type_arena, (KrtSourceType){.token = TOKEN_IDENTIFIER, .type_name = (char*)current_class});
            this_symbol->value_type = TOKEN_IDENTIFIER;
            this_symbol->is_initialized = 1;
            this_symbol->was_read = 0;
            semantic_bind_class_name(analyzer, this_symbol, current_class);
        }
    }
    for (int i = 0; i < param_count; i++) {
        const char* param_name = (function_node->type == AST_FUNCTION_DECLARATION)
                                     ? function_node->data.function_decl.parameters[i]
                                     : function_node->data.static_function_decl.parameters[i];
        KrtTokenType param_type = (function_node->type == AST_FUNCTION_DECLARATION)
                                      ? function_node->data.function_decl.parameter_types[i]
                                      : function_node->data.static_function_decl.parameter_types[i];
        if (!param_name || !param_name[0]) {
            semantic_analyzer_add_error_at(analyzer, function_node, "Function parameter is missing its name");
            symbol_table_pop_scope(analyzer->symbol_table);
            KRT_FREE(mangled_name);
            return result;
        }
        SymbolEntry* param_symbol = symbol_table_define(analyzer->symbol_table, param_name, SYMBOL_VARIABLE, 0, NULL);
        if (!param_symbol) {
            semantic_analyzer_add_error_at(analyzer, function_node, "Duplicate parameter '%s'", param_name);
            symbol_table_pop_scope(analyzer->symbol_table);
            KRT_FREE(mangled_name);
            return result;
        }
        param_symbol->value_type = param_type;
        if (function_node->function_type && i < function_node->function_type->parameter_count) {
            param_symbol->source_type = function_node->function_type->parameters[i];
            param_symbol->source_type.is_array_parameter = false;
        } else {
            param_symbol->source_type = (KrtSourceType){.token = param_type};
        }
        if (param_symbol->source_type.token == TOKEN_IDENTIFIER && param_symbol->source_type.type_name) {
            param_symbol->class_type_name = KRT_STRDUP(param_symbol->source_type.type_name);
            if (!param_symbol->class_type_name) {
                semantic_analyzer_add_error_at(analyzer, function_node, "Out of memory while naming parameter type");
                symbol_table_pop_scope(analyzer->symbol_table);
                KRT_FREE(mangled_name);
                return result;
            }
        }
        int is_array = (function_node->type == AST_FUNCTION_DECLARATION)
                           ? (function_node->data.function_decl.parameter_is_array
                                  ? function_node->data.function_decl.parameter_is_array[i]
                                  : 0)
                           : (function_node->data.static_function_decl.parameter_is_array
                                  ? function_node->data.static_function_decl.parameter_is_array[i]
                                  : 0);
        if (is_array) {
            param_symbol->is_array = 1;
        }
    }

    KrtSourceType saved_return = analyzer->current_return_type;
    KrtTokenType declared_return = (function_node->type == AST_FUNCTION_DECLARATION)
                                       ? function_node->data.function_decl.return_type
                                       : function_node->data.static_function_decl.return_type;
    analyzer->current_return_type =
        function_node->function_type ? function_node->function_type->result : (KrtSourceType){.token = declared_return};
    bool body_ok = semantic_analyzer_analyze_statement(analyzer, body);
    if (body_ok) {
        for (SymbolEntry* local = analyzer->symbol_table->current_scope->symbols; local; local = local->scope_next) {
            if (local->type == SYMBOL_VARIABLE && !local->is_initialized && local->was_read) {
                semantic_analyzer_add_error_at(analyzer, function_node, "Variable '%s' is read before it is assigned",
                                               local->name);
                body_ok = false;
            }
        }
    }
    if (body_ok &&
        !(analyzer->current_return_type.token == TOKEN_VOID && analyzer->current_return_type.pointer_depth == 0) &&
        !semantic_statement_guarantees_return(body)) {
        semantic_analyzer_add_error_at(analyzer, function_node, "Not all control paths return a value");
        body_ok = false;
    }
    analyzer->current_return_type = saved_return;
    symbol_table_pop_scope(analyzer->symbol_table);
    KRT_FREE(mangled_name);

    result.success = body_ok;
    result.param_count = param_count;
    result.function_symbol = func_symbol;
    return result;
}

bool semantic_analyzer_analyze_generic_instantiation(SemanticAnalyzer* analyzer, const char* base_type,
                                                     const char** type_args, int arg_count) {
    if (!analyzer || !base_type || !type_args || arg_count <= 0) {
        return false;
    }

    if (!generics_is_generic_type(analyzer->generic_registry, base_type)) {
        semantic_analyzer_add_error(analyzer, "Unknown generic type: %s", base_type);
        return false;
    }

    GenericTypeInfo* type_info = generics_get_type_info(analyzer->generic_registry, base_type);

    if (!type_info) {
        semantic_analyzer_add_error(analyzer, "Unknown generic type: %s", base_type);
        return false;
    }
    if (!type_info->declaration) {
        semantic_analyzer_add_error(analyzer, "Generic type '%s' has no declaration", base_type);
        KRT_FREE(type_info);
        return false;
    }
    ASTNode* declaration = type_info->declaration;
    if (declaration->type != AST_CLASS_DECLARATION) {
        semantic_analyzer_add_error(analyzer, "Invalid template declaration for: %s", base_type);
        KRT_FREE(type_info);
        return false;
    }

    if (!semantic_analyzer_validate_constraints(analyzer, declaration, type_args, arg_count)) {
        semantic_analyzer_add_error(analyzer, "Constraint validation failed for generic type: %s", base_type);
        KRT_FREE(type_info);
        return false;
    }

    KRT_FREE(type_info);

    bool success =
        generics_instantiate_type(analyzer->generic_registry, base_type, type_args, arg_count, analyzer->symbol_table);

    if (!success) {
        semantic_analyzer_add_error(analyzer, "Failed to instantiate generic type: %s", base_type);
        return false;
    }

    return true;
}

static bool semantic_type_name_is_value_type(const char* name) {
    if (!name || !name[0]) {
        return false;
    }
    KrtTokenType token = KrtTokenFromTypeName(name);
    return KrtTokenIntegerBits(token) > 0 || token == TOKEN_FLOAT32 || token == TOKEN_FLOAT64 || token == TOKEN_BOOL ||
           token == TOKEN_CHAR;
}

bool semantic_analyzer_validate_constraints(SemanticAnalyzer* analyzer, ASTNode* class_decl, const char** type_args,
                                            int arg_count) {
    if (!analyzer || !class_decl || class_decl->type != AST_CLASS_DECLARATION) {
        return false;
    }

    if (class_decl->data.class_decl.constraint_count == 0) {
        return true;
    }

    char** template_params = class_decl->data.class_decl.template_params;
    int template_param_count = class_decl->data.class_decl.template_param_count;

    if (!template_params || template_param_count == 0) {
        semantic_analyzer_add_error(analyzer, "Class has constraints but no template parameters");
        return false;
    }

    if (arg_count != template_param_count) {
        semantic_analyzer_add_error(analyzer, "Wrong number of type arguments: expected %d, got %d",
                                    template_param_count, arg_count);
        return false;
    }

    for (int param_idx = 0; param_idx < template_param_count; param_idx++) {
        const char* param_name = template_params[param_idx];
        bool has_class_constraint = false;
        bool has_struct_constraint = false;

        for (int i = 0; i < class_decl->data.class_decl.constraint_count; i++) {
            ASTNode* constraint = class_decl->data.class_decl.constraints[i];
            if (!constraint || constraint->type != AST_GENERIC_CONSTRAINT) {
                continue;
            }

            const char* c_param = constraint->data.generic_constraint.param_name;
            const char* c_type = constraint->data.generic_constraint.constraint_type;
            if (!c_param || !c_type) {
                semantic_analyzer_add_error(analyzer, "Invalid constraint: missing parameter or type");
                return false;
            }
            if (strcmp(c_param, param_name) == 0) {
                const char* constraint_type = c_type;
                if (strcmp(constraint_type, "class") == 0) {
                    has_class_constraint = true;
                } else if (strcmp(constraint_type, "struct") == 0) {
                    has_struct_constraint = true;
                }
            }
        }

        if (has_class_constraint && has_struct_constraint) {
            semantic_analyzer_add_error(analyzer, "Parameter '%s' has conflicting class and struct constraints",
                                        param_name);
            return false;
        }
    }

    for (int i = 0; i < class_decl->data.class_decl.constraint_count; i++) {
        ASTNode* constraint = class_decl->data.class_decl.constraints[i];
        if (!constraint || constraint->type != AST_GENERIC_CONSTRAINT) {
            continue;
        }

        const char* param_name = constraint->data.generic_constraint.param_name;
        const char* constraint_type = constraint->data.generic_constraint.constraint_type;

        if (!param_name || !constraint_type) {
            semantic_analyzer_add_error(analyzer, "Invalid constraint: missing parameter or type");
            return false;
        }

        int param_index = -1;
        for (int j = 0; j < template_param_count; j++) {
            if (template_params[j] && strcmp(template_params[j], param_name) == 0) {
                param_index = j;
                break;
            }
        }

        if (param_index == -1) {
            semantic_analyzer_add_error(analyzer, "Constraint parameter '%s' not found in template parameters",
                                        param_name);
            return false;
        }

        const char* type_arg = type_args[param_index];
        if (!type_arg) {
            semantic_analyzer_add_error(analyzer, "Missing type argument for parameter '%s'", param_name);
            return false;
        }

        if (strcmp(constraint_type, "class") == 0) {

            if (semantic_type_name_is_value_type(type_arg)) {
                semantic_analyzer_add_error(
                    analyzer,
                    "Type argument '%s' for parameter '%s' violates class constraint (must be reference type)",
                    type_arg, param_name);
                return false;
            }
        } else if (strcmp(constraint_type, "struct") == 0) {

            if (!semantic_type_name_is_value_type(type_arg)) {
                semantic_analyzer_add_error(
                    analyzer, "Type argument '%s' for parameter '%s' violates struct constraint (must be value type)",
                    type_arg, param_name);
                return false;
            }
        } else if (strcmp(constraint_type, "new()") == 0) {
            if (semantic_type_name_is_value_type(type_arg) || strcmp(type_arg, "object") == 0) {
                continue;
            }
            SymbolEntry* arg_class = semantic_analyzer_lookup_class(analyzer, type_arg);
            SymbolEntry* default_ctor = NULL;
            if (arg_class && arg_class->nested_table) {
                default_ctor =
                    semantic_lookup_method_by_arity(analyzer, arg_class->nested_table, type_arg, type_arg, 0, NULL);
                if (!default_ctor) {
                    char* ctor_key = name_mangle_constructor(type_arg, 0);
                    if (ctor_key) {
                        default_ctor = symbol_table_lookup(arg_class->nested_table, ctor_key);
                        KRT_FREE(ctor_key);
                    }
                }
            }
            bool implicit_default = arg_class && arg_class->class_declaration &&
                                    !semantic_class_has_explicit_constructor(arg_class, type_arg);
            if (!default_ctor && !implicit_default) {
                semantic_analyzer_add_error(
                    analyzer, "Type argument '%s' has no default constructor for the new() constraint", type_arg);
                return false;
            }
            continue;
        } else if (strcmp(constraint_type, "IDisposable") == 0) {
            if (!semantic_class_derives_from(analyzer, type_arg, constraint_type)) {
                semantic_analyzer_add_error(analyzer,
                                            "Type argument '%s' for parameter '%s' does not implement interface '%s'",
                                            type_arg, param_name, constraint_type);
                return false;
            }
        } else {
            semantic_analyzer_add_error(analyzer, "Unknown constraint type '%s'", constraint_type);
            return false;
        }
    }

    return true;
}

SymbolTable* semantic_analyzer_get_symbol_table(SemanticAnalyzer* analyzer) {
    return analyzer ? analyzer->symbol_table : NULL;
}

#include "TypeExpansion.inc"

SemanticAnalysisResult* semantic_analyzer_analyze(SemanticAnalyzer* analyzer, ASTNode* ast) {
    if (!analyzer || !ast) {
        return NULL;
    }
    SemanticAnalysisResult* result = (SemanticAnalysisResult*)KRT_MALLOC(sizeof(SemanticAnalysisResult));
    if (!result) {
        return NULL;
    }
    result->success = true;
    result->error_count = 0;
    result->warning_count = 0;
    result->symbol_table = analyzer->symbol_table;
    result->error_messages = NULL;
    if (analyzer->error_report) {
        KrtErrorReportSetFilePath(analyzer->error_report, NULL);
        KrtErrorReportSetSourceCode(analyzer->error_report, NULL);
        if (!analyzer->error_report_baseline_set) {
            analyzer->error_report_baseline_errors = analyzer->error_report->error_count;
            analyzer->error_report_baseline_warnings = analyzer->error_report->warning_count;
            analyzer->error_report_baseline_set = true;
        } else if (analyzer->error_count > analyzer->error_report_baseline_errors ||
                   analyzer->warning_count > analyzer->error_report_baseline_warnings) {
            analyzer->error_report_baseline_errors = analyzer->error_report->error_count;
            analyzer->error_report_baseline_warnings = analyzer->error_report->warning_count;
        } else {
            if (analyzer->error_report->error_count > analyzer->error_report_baseline_errors) {
                analyzer->error_report->error_count = analyzer->error_report_baseline_errors;
            }
            analyzer->error_report->warning_count = analyzer->error_report_baseline_warnings;
        }
    }
    int baseline_errors = analyzer->error_count;
    int baseline_warnings = analyzer->warning_count;
    analyzer->error_count = 0;
    analyzer->warning_count = 0;
    if (!analyzer->project_namespaces_collected_from_exports) {
        semantic_analyzer_collect_project_namespaces(analyzer, ast);
    }
    if (analyzer->project_namespace_collection_failed) {
        semantic_analyzer_add_error(analyzer, "Out of memory while collecting project namespaces");
        result->success = false;
    }
    if (!semantic_expand_types(analyzer, ast)) {
        result->success = false;
        goto finish_analysis;
    }
    if (ast->type == AST_PROGRAM) {
        for (int i = 0; i < ast->data.block.statement_count; i++) {
            ASTNode* decl = ast->data.block.statements[i];
            if (decl && decl->type == AST_USING_DIRECTIVE) {
                if (!semantic_analyzer_analyze_statement(analyzer, decl)) {
                    result->success = false;
                }
            }
        }
        if (!semantic_analyzer_analyze_dependencies(analyzer)) {
            result->success = false;
        }
        for (int i = 0; i < ast->data.block.statement_count; i++) {
            ASTNode* decl = ast->data.block.statements[i];
            if (decl && decl->type == AST_NAMESPACE_DECLARATION) {
                if (!semantic_analyzer_analyze_statement(analyzer, decl)) {
                    result->success = false;
                }
            }
        }
        for (int i = 0; i < ast->data.block.statement_count; i++) {
            ASTNode* decl = ast->data.block.statements[i];
            if (!decl || decl->type != AST_VARIABLE_DECLARATION) {
                continue;
            }
            if (decl->data.variable_decl.is_let) {
                semantic_analyzer_add_error_at(analyzer, decl, "let cannot be used at global scope, use var instead");
                result->success = false;
                continue;
            }
            decl->type = AST_STATIC_VARIABLE_DECLARATION;
            decl->data.static_variable_decl.is_const = 0;
        }
        for (int i = 0; i < ast->data.block.statement_count; i++) {
            ASTNode* decl = ast->data.block.statements[i];
            if (decl && decl->type == AST_STATIC_VARIABLE_DECLARATION) {
                semantic_predeclare_static_variable(analyzer, decl);
            }
        }
        for (int i = 0; i < ast->data.block.statement_count; i++) {
            ASTNode* decl = ast->data.block.statements[i];
            if (decl && decl->type == AST_CLASS_DECLARATION) {
                const char* class_name = decl->data.class_decl.name;
                SymbolEntry* existing = symbol_table_lookup_current_scope(analyzer->symbol_table, class_name);
                if (!existing) {
                    SymbolEntry* class_sym = symbol_table_declare(analyzer->symbol_table, class_name, SYMBOL_CLASS, 0);
                    if (class_sym) {
                        class_sym->state = SYMBOL_FORWARD_REF;
                        class_sym->class_declaration = decl;
                        if (!class_sym->nested_table) {
                            class_sym->nested_table = symbol_table_create();
                        }
                    }
                } else if (existing->state == SYMBOL_FORWARD_REF) {
                    semantic_analyzer_add_error(analyzer, "Class %s already declared", class_name);
                    result->success = false;
                }
            }
        }
        for (int i = 0; i < ast->data.block.statement_count; i++) {
            ASTNode* decl = ast->data.block.statements[i];
            if (decl && decl->type == AST_DELEGATE_DECLARATION) {
                if (!semantic_declare_delegate(analyzer, decl)) {
                    result->success = false;
                }
            }
        }
        for (int i = 0; i < ast->data.block.statement_count; i++) {
            ASTNode* decl = ast->data.block.statements[i];
            if (decl && (decl->type == AST_FUNCTION_DECLARATION || decl->type == AST_STATIC_FUNCTION_DECLARATION)) {
                const char* fn = (decl->type == AST_FUNCTION_DECLARATION) ? decl->data.function_decl.name
                                                                          : decl->data.static_function_decl.name;
                if (!symbol_table_lookup(analyzer->symbol_table, fn)) {
                    SymbolEntry* pre = symbol_table_define(analyzer->symbol_table, fn, SYMBOL_FUNCTION, 0, NULL);
                    if (pre) {
                        pre->state = SYMBOL_FORWARD_REF;
                        pre->source_type = KrtSourceTypeClone(
                            analyzer->type_arena, (KrtSourceType){.token = TOKEN_FN, .function = decl->function_type});
                        pre->value_type = (decl->type == AST_FUNCTION_DECLARATION)
                                              ? decl->data.function_decl.return_type
                                              : decl->data.static_function_decl.return_type;
                    }
                }
            }
        }
        for (int i = 0; i < ast->data.block.statement_count; i++) {
            ASTNode* decl = ast->data.block.statements[i];
            if (decl && decl->type == AST_CLASS_DECLARATION) {
                if (!semantic_analyzer_analyze_statement(analyzer, decl)) {
                    result->success = false;
                }
            }
        }
        for (int i = 0; i < ast->data.block.statement_count; i++) {
            ASTNode* decl = ast->data.block.statements[i];
            if (decl && decl->type == AST_STATIC_VARIABLE_DECLARATION) {
                if (!semantic_analyzer_analyze_static_variable_decl(analyzer, decl)) {
                    result->success = false;
                }
            }
        }
        for (int i = 0; i < ast->data.block.statement_count; i++) {
            ASTNode* decl = ast->data.block.statements[i];
            if (decl && (decl->type == AST_FUNCTION_DECLARATION || decl->type == AST_STATIC_FUNCTION_DECLARATION)) {
                FunctionAnalysisResult func_result = semantic_analyzer_analyze_function(analyzer, decl);
                if (!func_result.success) {
                    result->success = false;
                }
            }
        }
        for (int i = 0; i < ast->data.block.statement_count; i++) {
            ASTNode* stmt = ast->data.block.statements[i];
            if (!stmt || stmt->type == AST_VARIABLE_DECLARATION || stmt->type == AST_FUNCTION_DECLARATION ||
                stmt->type == AST_STATIC_FUNCTION_DECLARATION || stmt->type == AST_CLASS_DECLARATION ||
                stmt->type == AST_STATIC_VARIABLE_DECLARATION || stmt->type == AST_NAMESPACE_DECLARATION ||
                stmt->type == AST_USING_DIRECTIVE || stmt->type == AST_DELEGATE_DECLARATION) {
                continue;
            }
            if (!semantic_analyzer_analyze_statement(analyzer, stmt)) {
                result->success = false;
            }
        }
        if (analyzer->global_symbol_table) {
            analyzer->symbol_table = analyzer->global_symbol_table;
        }
    } else if (ast->type == AST_FUNCTION_DECLARATION || ast->type == AST_STATIC_FUNCTION_DECLARATION) {
        FunctionAnalysisResult func_result = semantic_analyzer_analyze_function(analyzer, ast);
        if (!func_result.success) {
            result->success = false;
        }
    } else if (ast->type == AST_BLOCK) {
        if (!semantic_analyzer_analyze_statement(analyzer, ast)) {
            result->success = false;
        }
    } else {
        if (!semantic_analyzer_analyze_statement(analyzer, ast)) {
            result->success = false;
        }
    }
    if (!symbol_table_check_undefined(analyzer->symbol_table)) {
        result->success = false;
    }
    if (!analyzer->has_entry_point) {
        SymbolEntry* main_sym = symbol_table_lookup_scope_chain(analyzer->symbol_table, "main");
        if (!main_sym && analyzer->global_symbol_table) {
            main_sym = symbol_table_lookup(analyzer->global_symbol_table, "main");
        }
        if (main_sym && main_sym->type == SYMBOL_FUNCTION && main_sym->state == SYMBOL_DEFINED) {
            analyzer->has_entry_point = true;
        }
    }
    if (!analyzer->has_entry_point && analyzer->require_entry_point) {
        semantic_analyzer_add_warning(
            analyzer,
            "No entry point (main function) defined. The program will not have a valid starting point for execution.");
    }
    semantic_attach_imported_classes(analyzer, ast);
finish_analysis:
    if (analyzer->error_count > 0 || baseline_errors > 0) {
        result->success = false;
    }
    result->error_count = analyzer->error_count + baseline_errors;
    result->warning_count = analyzer->warning_count + baseline_warnings;
    result->error_report = analyzer->error_report;
    analyzer->error_count = baseline_errors;
    analyzer->warning_count = baseline_warnings;
    return result;
}

static char* resolve_using_path(char** path_parts, int path_length, bool* is_wildcard) {
    if (!path_parts || path_length <= 0) {
        return NULL;
    }

    *is_wildcard = false;

    int capacity = 256;
    char* resolved = (char*)KRT_MALLOC(capacity);
    if (!resolved) {
        return NULL;
    }
    int len = 0;
    resolved[0] = '\0';

    for (int i = 0; i < path_length; i++) {
        if (!path_parts[i]) {
            KRT_FREE(resolved);
            return NULL;
        }
        if (strcmp(path_parts[i], "*") == 0) {
            *is_wildcard = true;
            break;
        }

        size_t part_length = strlen(path_parts[i]);
        if (part_length + (size_t)len + 2 > (size_t)INT_MAX) {
            KRT_FREE(resolved);
            return NULL;
        }
        int part_len = (int)part_length;
        if (len + part_len + 2 > capacity) {
            if (len + part_len + 2 > INT_MAX / 2) {
                KRT_FREE(resolved);
                return NULL;
            }
            int new_capacity = (len + part_len + 2) * 2;
            char* grown = (char*)KRT_REALLOC(resolved, new_capacity);
            if (!grown) {
                KRT_FREE(resolved);
                return NULL;
            }
            resolved = grown;
            capacity = new_capacity;
        }

        if (i > 0) {
            resolved[len++] = '.';
            resolved[len] = '\0';
        }

        strcat(resolved + len, path_parts[i]);
        len += part_len;
    }

    /* Namespaces are dotted internally; only the filesystem path uses '/'. */
    for (int i = 0; i < len; i++) {
        if (resolved[i] == '.') {
            resolved[i] = '/';
        }
    }
    return resolved;
}

static bool namespace_matches_using(const char* namespace_name, const UsingDirective* directive) {
    if (!namespace_name || !directive || !directive->namespace_path || directive->path_length <= 0) {
        return false;
    }

    const char* current = namespace_name;
    for (int i = 0; i < directive->path_length; i++) {
        const char* part = directive->namespace_path[i];
        if (!part) {
            return false;
        }
        if (strcmp(part, "*") == 0) {
            /* A trailing wildcard covers the namespace prefix itself and any
             * nested namespace below it. */
            return i + 1 == directive->path_length;
        }
        size_t length = strlen(part);
        if (strncmp(current, part, length) != 0) {
            return false;
        }
        current += length;
        if (i + 1 < directive->path_length) {
            if (*current == '.') {
                current++;
            } else if (strcmp(directive->namespace_path[i + 1], "*") != 0 || *current != '\0') {
                return false;
            }
        }
    }
    return *current == '\0' || *current == '.';
}

static bool semantic_analyzer_using_is_project_namespace(const SemanticAnalyzer* analyzer,
                                                         const UsingDirective* directive) {
    if (!analyzer || !directive) {
        return false;
    }
    for (int i = 0; i < analyzer->project_namespace_count; i++) {
        if (namespace_matches_using(analyzer->project_namespace_names[i], directive) ||
            (directive->is_alias && using_path_has_project_prefix(analyzer->project_namespace_names[i], directive))) {
            return true;
        }
    }
    return false;
}

static char* try_file_path(const char* path, bool* out_oom) {
    if (out_oom) {
        *out_oom = false;
    }
    if (!path) {
        return NULL;
    }

    FILE* fp = fopen(path, "r");
    if (fp) {
        fclose(fp);
        char* copy = KRT_STRDUP(path);
        if (!copy && out_oom) {
            *out_oom = true;
        }
        return copy;
    }
    return NULL;
}

struct KrtLibIndexEntry {
    char* class_name;
    char* path;
};

static uint32_t lib_index_hash_name(const char* name) {
    uint32_t hash = 2166136261u;
    for (const unsigned char* p = (const unsigned char*)name; *p; p++) {
        hash ^= *p;
        hash *= 16777619u;
    }
    return hash;
}

static void lib_index_free(SemanticAnalyzer* analyzer) {
    for (int i = 0; i < analyzer->lib_entry_count; i++) {
        KRT_FREE(analyzer->lib_entries[i].class_name);
        KRT_FREE(analyzer->lib_entries[i].path);
    }
    KRT_FREE(analyzer->lib_entries);
    KRT_FREE(analyzer->lib_hash);
    analyzer->lib_entries = NULL;
    analyzer->lib_entry_count = 0;
    analyzer->lib_entry_capacity = 0;
    analyzer->lib_hash = NULL;
    analyzer->lib_hash_capacity = 0;
    analyzer->lib_index_built = false;
}

/* Rebuild the open-addressed table after a grow. Slots hold entry index + 1. */
static bool lib_index_rehash(SemanticAnalyzer* analyzer, uint32_t capacity) {
    uint32_t* slots = (uint32_t*)KRT_CALLOC(capacity, sizeof(uint32_t));
    if (!slots) {
        return false;
    }
    const uint32_t mask = capacity - 1;
    for (int i = 0; i < analyzer->lib_entry_count; i++) {
        uint32_t pos = lib_index_hash_name(analyzer->lib_entries[i].class_name) & mask;
        while (slots[pos] != 0) {
            pos = (pos + 1) & mask;
        }
        slots[pos] = (uint32_t)(i + 1);
    }
    KRT_FREE(analyzer->lib_hash);
    analyzer->lib_hash = slots;
    analyzer->lib_hash_capacity = capacity;
    return true;
}

static void lib_index_insert(SemanticAnalyzer* analyzer, const char* class_name, const char* path) {
    if (analyzer->lib_hash) {
        const uint32_t mask = analyzer->lib_hash_capacity - 1;
        uint32_t pos = lib_index_hash_name(class_name) & mask;
        while (analyzer->lib_hash[pos] != 0) {
            const char* existing = analyzer->lib_entries[analyzer->lib_hash[pos] - 1].class_name;
            if (existing && strcmp(existing, class_name) == 0) {
                return; /* first file wins, same as the old readdir order */
            }
            pos = (pos + 1) & mask;
        }
    }

    if (analyzer->lib_entry_count >= analyzer->lib_entry_capacity) {
        int capacity = analyzer->lib_entry_capacity == 0 ? 32 : analyzer->lib_entry_capacity * 2;
        struct KrtLibIndexEntry* grown =
            (struct KrtLibIndexEntry*)KRT_REALLOC(analyzer->lib_entries,
                                                  (size_t)capacity * sizeof(struct KrtLibIndexEntry));
        if (!grown) {
            return;
        }
        analyzer->lib_entries = grown;
        analyzer->lib_entry_capacity = capacity;
    }

    char* name_copy = KRT_STRDUP(class_name);
    char* path_copy = KRT_STRDUP(path);
    if (!name_copy || !path_copy) {
        KRT_FREE(name_copy);
        KRT_FREE(path_copy);
        return;
    }

    int index = analyzer->lib_entry_count;
    analyzer->lib_entries[index].class_name = name_copy;
    analyzer->lib_entries[index].path = path_copy;
    analyzer->lib_entry_count++;

    if (!analyzer->lib_hash || (uint32_t)analyzer->lib_entry_count * 10 >= analyzer->lib_hash_capacity * 7) {
        uint32_t next = analyzer->lib_hash_capacity == 0 ? 64 : analyzer->lib_hash_capacity * 2;
        if (!lib_index_rehash(analyzer, next)) {
            return;
        }
    }

    const uint32_t mask = analyzer->lib_hash_capacity - 1;
    uint32_t pos = lib_index_hash_name(name_copy) & mask;
    while (analyzer->lib_hash[pos] != 0) {
        pos = (pos + 1) & mask;
    }
    analyzer->lib_hash[pos] = (uint32_t)(index + 1);
}

static void lib_index_scan(SemanticAnalyzer* analyzer, const char* directory, int depth) {
    if (depth > 2) {
        return;
    }
    DIR* dir = opendir(directory);
    if (!dir) {
        return;
    }

    /* Files first, then subdirectories: matches the old lookup order. */
    struct dirent* entry;
    while ((entry = readdir(dir)) != NULL) {
        if (entry->d_name[0] == '.') {
            continue;
        }
        size_t name_length = strlen(entry->d_name);
        if (name_length <= 4 || strcmp(entry->d_name + name_length - 4, ".krt") != 0) {
            continue;
        }
        char full[1280];
        int length = snprintf(full, sizeof(full), "%s/%s", directory, entry->d_name);
        if (length < 0 || (size_t)length >= sizeof(full)) {
            continue;
        }
        struct stat info;
        if (stat(full, &info) != 0 || !S_ISREG(info.st_mode)) {
            continue;
        }
        char stem[512];
        size_t stem_length = name_length - 4;
        if (stem_length >= sizeof(stem)) {
            continue;
        }
        memcpy(stem, entry->d_name, stem_length);
        stem[stem_length] = '\0';
        lib_index_insert(analyzer, stem, full);
    }

    rewinddir(dir);
    while ((entry = readdir(dir)) != NULL) {
        if (entry->d_name[0] == '.') {
            continue;
        }
        char sub[1280];
        int length = snprintf(sub, sizeof(sub), "%s/%s", directory, entry->d_name);
        if (length < 0 || (size_t)length >= sizeof(sub)) {
            continue;
        }
        struct stat info;
        if (stat(sub, &info) != 0 || !S_ISDIR(info.st_mode)) {
            continue;
        }
        lib_index_scan(analyzer, sub, depth + 1);
    }
    closedir(dir);
}

static void lib_index_build(SemanticAnalyzer* analyzer) {
    if (!analyzer || analyzer->lib_index_built || !analyzer->libs_path) {
        return;
    }
    analyzer->lib_index_built = true;
    lib_index_scan(analyzer, analyzer->libs_path, 0);
}

static const char* lib_index_find(SemanticAnalyzer* analyzer, const char* class_name) {
    lib_index_build(analyzer);
    if (!analyzer->lib_hash) {
        return NULL;
    }
    const uint32_t mask = analyzer->lib_hash_capacity - 1;
    uint32_t pos = lib_index_hash_name(class_name) & mask;
    while (analyzer->lib_hash[pos] != 0) {
        const char* existing = analyzer->lib_entries[analyzer->lib_hash[pos] - 1].class_name;
        if (existing && strcmp(existing, class_name) == 0) {
            return analyzer->lib_entries[analyzer->lib_hash[pos] - 1].path;
        }
        pos = (pos + 1) & mask;
    }
    return NULL;
}

static bool semantic_try_lazy_import_class(SemanticAnalyzer* analyzer, const char* class_name) {
    if (!analyzer || !class_name || !analyzer->libs_path) {
        return false;
    }

    char path[1024];
    int length = snprintf(path, sizeof(path), "%s/%s.krt", analyzer->libs_path, class_name);
    if (length < 0 || (size_t)length >= sizeof(path)) {
        semantic_analyzer_add_error(analyzer, "Using: library path for '%s' is too long", class_name);
        return false;
    }
    FILE* fp = fopen(path, "r");
    if (fp) {
        fclose(fp);
        return import_krt_file(analyzer, path);
    }

    /* Unqualified class: consult the library index instead of rescanning the
     * whole libs tree for every reference. */
    const char* indexed = lib_index_find(analyzer, class_name);
    if (!indexed) {
        return false;
    }
    return import_krt_file(analyzer, indexed);
}

static int semantic_analyzer_find_imported_file(SemanticAnalyzer* analyzer, const char* file_path) {
    if (!analyzer || !file_path) {
        return -1;
    }
    for (int i = 0; i < analyzer->imported_source_count; i++) {
        if (strcmp(analyzer->imported_source_paths[i], file_path) == 0) {
            return i;
        }
    }
    return -1;
}

static bool semantic_analyzer_has_imported_file(SemanticAnalyzer* analyzer, const char* file_path) {
    return semantic_analyzer_find_imported_file(analyzer, file_path) >= 0;
}

static bool semantic_analyzer_remember_imported_file(SemanticAnalyzer* analyzer, const char* file_path) {
    if (semantic_analyzer_has_imported_file(analyzer, file_path)) {
        return true;
    }
    if (analyzer->imported_source_count == analyzer->imported_source_capacity) {
        if (!krt_capacity_can_grow(analyzer->imported_source_capacity, sizeof(*analyzer->imported_source_paths))) {
            return false;
        }
        int capacity = analyzer->imported_source_capacity == 0 ? 8 : analyzer->imported_source_capacity * 2;
        char** paths = KRT_MALLOC((size_t)capacity * sizeof(*paths));
        bool* failures = KRT_MALLOC((size_t)capacity * sizeof(*failures));
        if (!paths || !failures) {
            KRT_FREE(paths);
            KRT_FREE(failures);
            return false;
        }
        for (int i = 0; i < analyzer->imported_source_count; i++) {
            paths[i] = analyzer->imported_source_paths[i];
            failures[i] = analyzer->imported_source_failed[i];
        }
        KRT_FREE(analyzer->imported_source_paths);
        KRT_FREE(analyzer->imported_source_failed);
        analyzer->imported_source_paths = paths;
        analyzer->imported_source_failed = failures;
        analyzer->imported_source_capacity = capacity;
    }
    char* copy = KRT_STRDUP(file_path);
    if (!copy) {
        return false;
    }
    analyzer->imported_source_paths[analyzer->imported_source_count] = copy;
    analyzer->imported_source_failed[analyzer->imported_source_count] = false;
    analyzer->imported_source_count++;
    return true;
}

#include "SemanticImports.inc"

bool semantic_analyzer_analyze_dependencies(SemanticAnalyzer* analyzer) {
    if (!analyzer || analyzer->using_count == 0) {
        return true;
    }

    bool success = true;

    for (int i = 0; i < analyzer->using_count; i++) {
        UsingDirective* directive = analyzer->using_directives[i];
        if (!directive || !directive->namespace_path || directive->path_length == 0) {
            semantic_analyzer_add_error(analyzer, "Using: malformed using directive");
            success = false;
            continue;
        }
        if (semantic_analyzer_using_is_project_namespace(analyzer, directive)) {
            continue;
        }
        bool is_wildcard = false;
        char* relative_path = resolve_using_path(directive->namespace_path, directive->path_length, &is_wildcard);
        if (!relative_path) {
            semantic_analyzer_add_error(analyzer, "Using: unable to resolve import path");
            success = false;
            continue;
        }

        const char* libs_dir = analyzer->libs_path ? analyzer->libs_path : "./libs";
        char folder_path_resolved[1024];
        int folder_length =
            snprintf(folder_path_resolved, sizeof(folder_path_resolved), "%s/%s", libs_dir, relative_path);
        if (folder_length < 0 || (size_t)folder_length >= sizeof(folder_path_resolved)) {
            semantic_analyzer_add_error(analyzer, "Using: import path is too long");
            KRT_FREE(relative_path);
            success = false;
            continue;
        }

        if (is_wildcard) {
            if (!import_namespace_folder(analyzer, folder_path_resolved)) {
                success = false;
            }
            KRT_FREE(relative_path);
            continue;
        }

        struct stat st;
        if (stat(folder_path_resolved, &st) == 0 && S_ISDIR(st.st_mode)) {
            if (!import_namespace_folder(analyzer, folder_path_resolved)) {
                success = false;
            }
            KRT_FREE(relative_path);
            continue;
        }

        char file_path_with_ext[1024];
        int file_length =
            snprintf(file_path_with_ext, sizeof(file_path_with_ext), "%s/%s.krt", libs_dir, relative_path);
        if (file_length < 0 || (size_t)file_length >= sizeof(file_path_with_ext)) {
            semantic_analyzer_add_error(analyzer, "Using: import path is too long");
            KRT_FREE(relative_path);
            success = false;
            continue;
        }
        bool path_oom = false;
        char* file_path = try_file_path(file_path_with_ext, &path_oom);

        if (!file_path) {
            if (path_oom) {
                semantic_analyzer_add_error(analyzer, "Out of memory while resolving import path");
            } else {
                semantic_analyzer_add_error(analyzer, "Using: cannot find '%s' in project libraries '%s'",
                                            relative_path, libs_dir);
            }
            KRT_FREE(relative_path);
            success = false;
            continue;
        }

        if (!import_krt_file(analyzer, file_path)) {
            success = false;
        }

        KRT_FREE(relative_path);
        KRT_FREE(file_path);
    }

    return success;
}
