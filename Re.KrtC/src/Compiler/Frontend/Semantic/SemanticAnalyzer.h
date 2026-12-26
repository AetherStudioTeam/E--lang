#ifndef KRT_SEMANTIC_ANALYZER_H
#define KRT_SEMANTIC_ANALYZER_H

#include <stdint.h>

#include "SymbolTable.h"
#include "../Parser/Ast.h"
#include "../../Middle/Ir/Ir.h"
#include "Generics.h"
#include "../CompilerError.h"

/** @brief One `using` directive recorded by the analyzer.
 *
 * Owned by the analyzer; `alias` and every `namespace_path` entry are
 * heap-allocated copies released by semantic_analyzer_destroy. */
typedef struct UsingDirective {
    /** Local alias for the imported namespace, or NULL when unaliased. */
    char* alias;
    /** Imported namespace path segments, owned by the directive. */
    char** namespace_path;
    /** Number of entries in namespace_path. */
    int path_length;
    /** Non-zero when the directive introduces an alias. */
    int is_alias;
} UsingDirective;

/** @brief Tuple destructuring binding recorded during analysis.
 *
 * `node` and `symbol` are borrowed from the AST and symbol table; `elements`
 * is owned by the analyzer and released by semantic_analyzer_destroy. */
typedef struct SemanticTupleBinding {
    ASTNode* node;
    SymbolEntry* symbol;
    KrtSourceType* elements;
    int count;
} SemanticTupleBinding;

/** @brief State of one semantic analysis session.
 *
 * Create with semantic_analyzer_create and release with
 * semantic_analyzer_destroy. The analyzer owns its symbol tables, type arena,
 * generic registry (unless shared), error report and diagnostic buffers; all
 * pointers returned by accessors are borrowed unless documented otherwise.
 * An analyzer is not thread-safe; callers must serialize access. */
typedef struct SemanticAnalyzer {
    SymbolTable* symbol_table;
    SymbolTable* global_symbol_table;
    KrtIRBuilder* ir_builder;
    int error_count;
    int warning_count;
    int error_report_baseline_errors;
    int error_report_baseline_warnings;
    bool error_report_baseline_set;
    bool has_entry_point;
    bool require_entry_point;
    char* entry_point_name;
    char** class_name_stack;
    int class_stack_size;
    int class_stack_capacity;
    GenericRegistry* generic_registry;
    bool generic_registry_shared;
    int is_unsafe_mode;
    int unsafe_mem;
    KrtArena* type_arena;
    KrtSourceType current_return_type;
    int point_depth;
    int breakable_depth;
    int loop_depth;
    int catch_depth;
    UsingDirective** using_directives;
    int using_count;
    int using_capacity;
    char** project_namespace_names;
    int project_namespace_count;
    int project_namespace_capacity;
    bool project_namespace_collection_failed;
    char** imported_source_paths;
    bool* imported_source_failed;
    int imported_source_count;
    int imported_source_capacity;
    char* input_file_path;
    char* libs_path;
    /*
     * Index of every .krt file under libs/, keyed by file stem, built on the
     * lookup. Resolving an unqualified class used to re-scan the whole library
     * tree (opendir + two levels of readdir) for every lookup, which is linear
     * in the number of library files per reference.
     */
    struct KrtLibIndexEntry* lib_entries;
    int lib_entry_count;
    int lib_entry_capacity;
    uint32_t* lib_hash;
    uint32_t lib_hash_capacity;
    bool lib_index_built;
    void* pipeline;
    KrtErrorReport* error_report;
    int lambda_depth;
    bool project_namespaces_collected_from_exports;
    ASTNode** imported_class_declarations;
    int imported_class_count;
    int imported_class_capacity;
    bool imported_classes_attached;
    SymbolEntry** const_symbols;
    long* const_values;
    int const_count;
    int const_capacity;
    SemanticTupleBinding* tuple_bindings;
    int tuple_binding_count;
    int tuple_binding_capacity;
} SemanticAnalyzer;

/** @brief Result of one semantic_analyzer_analyze call.
 *
 * The result struct is heap-allocated and owned by the caller, who releases
 * it with KRT_FREE. The symbol_table and error_report pointers are borrowed
 * from the analyzer: they stay valid only until semantic_analyzer_destroy or
 * the next semantic_analyzer_analyze call, which resets the report to the
 * baseline collected before analysis. */
typedef struct SemanticAnalysisResult {
    /** True when analysis completed without errors. */
    bool success;
    /** Number of errors reported during this analysis run. */
    int error_count;
    /** Number of warnings reported during this analysis run. */
    int warning_count;
    /** Borrowed symbol table owned by the analyzer. */
    SymbolTable* symbol_table;
    /** Optional formatted error summary owned by the result, or NULL. */
    char* error_messages;
    /** Borrowed error report owned by the analyzer. */
    KrtErrorReport* error_report;
} SemanticAnalysisResult;

/** @brief Create an analyzer with built-in symbols, an error report and a type arena.
 * @return A new analyzer owned by the caller, or NULL when allocation fails. */
SemanticAnalyzer* semantic_analyzer_create(void);

/** @brief Destroy an analyzer and every resource it owns.
 * @param analyzer Analyzer to destroy; NULL is ignored. */
void semantic_analyzer_destroy(SemanticAnalyzer* analyzer);

/** @brief Return the analyzer's current symbol table.
 * @param analyzer Analyzer to query.
 * @return Borrowed symbol table owned by the analyzer, or NULL when analyzer is NULL. */
SymbolTable* semantic_analyzer_get_symbol_table(SemanticAnalyzer* analyzer);

/** @brief Analyze a program, function, block or statement AST.
 * @param analyzer Analyzer to run; must not be NULL.
 * @param ast Root AST node to analyze; must not be NULL.
 * @return Heap-allocated result owned by the caller (release with KRT_FREE), or NULL when analyzer/ast is
 *         NULL or allocation fails. The result's symbol_table and error_report are borrowed from the analyzer. */
SemanticAnalysisResult* semantic_analyzer_analyze(SemanticAnalyzer* analyzer, ASTNode* ast);

/** @brief Result of analyzing a single function declaration.
 *
 * `function_symbol` is borrowed from the analyzer's symbol table and stays
 * valid until semantic_analyzer_destroy. */
typedef struct FunctionAnalysisResult {
    /** True when the signature and body analyzed cleanly. */
    bool success;
    /** Number of declared parameters. */
    int param_count;
    /** Borrowed function symbol, or NULL when analysis failed early. */
    SymbolEntry* function_symbol;
} FunctionAnalysisResult;

/** @brief Analyze one function declaration, including its body.
 * @param analyzer Analyzer to run.
 * @param function_node AST_FUNCTION_DECLARATION or AST_STATIC_FUNCTION_DECLARATION node.
 * @return Result by value; success is false and an error is recorded when the node is invalid or analysis fails. */
FunctionAnalysisResult semantic_analyzer_analyze_function(SemanticAnalyzer* analyzer, ASTNode* function_node);

/** @brief Analyze one statement node.
 * @param analyzer Analyzer to run.
 * @param stmt Statement AST node.
 * @return True on success; false when analyzer/stmt is NULL or a diagnostic was recorded. */
bool semantic_analyzer_analyze_statement(SemanticAnalyzer* analyzer, ASTNode* stmt);

/** @brief Analyze one expression node and resolve its type.
 * @param analyzer Analyzer to run.
 * @param expr Expression AST node.
 * @return True on success; false when analyzer/expr is NULL or a diagnostic was recorded. */
bool semantic_analyzer_analyze_expression(SemanticAnalyzer* analyzer, ASTNode* expr);

/** @brief Analyze one variable declaration and define it in the current scope.
 * @param analyzer Analyzer to run.
 * @param var_decl AST_VARIABLE_DECLARATION node.
 * @return True on success; false when analyzer/var_decl is NULL or validation fails. */
bool semantic_analyzer_analyze_variable_decl(SemanticAnalyzer* analyzer, ASTNode* var_decl);

/** @brief Validate generic constraints for a class declaration against type arguments.
 * @param analyzer Analyzer used to resolve constraint types.
 * @param class_decl AST_CLASS_DECLARATION node carrying the constraints.
 * @param type_args Type argument names; may be NULL only when arg_count is 0.
 * @param arg_count Number of type arguments.
 * @return True when all constraints are satisfied; false on invalid arguments or a violated constraint. */
bool semantic_analyzer_validate_constraints(SemanticAnalyzer* analyzer, ASTNode* class_decl, const char** type_args,
                                            int arg_count);

/** @brief Validate and instantiate a generic type into the analyzer's symbol table.
 * @param analyzer Analyzer owning the generic registry and target symbol table.
 * @param base_type Registered generic type name.
 * @param type_args Type argument names; must contain arg_count non-NULL entries.
 * @param arg_count Number of type arguments; must be positive.
 * @return True when the instantiation was defined; false and an error is recorded otherwise. */
bool semantic_analyzer_analyze_generic_instantiation(SemanticAnalyzer* analyzer, const char* base_type,
                                                     const char** type_args, int arg_count);

/** @brief Analyze a call expression, resolving overloads and checking arguments.
 * @param analyzer Analyzer to run.
 * @param call_expr AST_CALL node with a non-NULL callee name.
 * @return True on success; false when analyzer/call_expr is NULL, the node is not a call, or checking fails. */
bool semantic_analyzer_analyze_function_call(SemanticAnalyzer* analyzer, ASTNode* call_expr);

/** @brief Resolve all recorded `using` directives and import their declarations.
 * @param analyzer Analyzer whose using directives are resolved.
 * @return True when every directive resolved (also when there are none); false and an error is recorded otherwise. */
bool semantic_analyzer_analyze_dependencies(SemanticAnalyzer* analyzer);

/** @brief Record an error without source location.
 * @param analyzer Analyzer receiving the diagnostic; NULL prints through KrtError.
 * @param format printf-style message format.
 * @return Nothing; increments error_count and appends to error_report when present. */
void semantic_analyzer_add_error(SemanticAnalyzer* analyzer, const char* format, ...)
    __attribute__((format(printf, 2, 3)));

/** @brief Record an error at an AST node's line and column.
 * @param analyzer Analyzer receiving the diagnostic.
 * @param node Node supplying line/column; NULL records location 0.
 * @param format printf-style message format.
 * @return Nothing; increments error_count and appends to error_report when present. */
void semantic_analyzer_add_error_at(SemanticAnalyzer* analyzer, ASTNode* node, const char* format, ...)
    __attribute__((format(printf, 3, 4)));

/** @brief Record an error at an explicit location with an optional hint.
 * @param analyzer Analyzer receiving the diagnostic; NULL prints the message through KrtError.
 * @param line Source line, or 0 when unknown.
 * @param column Source column, or 0 when unknown.
 * @param message Diagnostic text; copied by the error report.
 * @param hint Optional hint text, or NULL.
 * @return Nothing; increments error_count and appends to error_report when present. */
void semantic_analyzer_add_error_ex(SemanticAnalyzer* analyzer, int line, int column, const char* message,
                                    const char* hint);

/** @brief Record a warning and add it to the error report when present.
 * @param analyzer Analyzer receiving the diagnostic.
 * @param format printf-style message format.
 * @return Nothing; increments warning_count and appends a KRT_ERROR_WARNING entry or emits KRT_WARNING. */
void semantic_analyzer_add_warning(SemanticAnalyzer* analyzer, const char* format, ...)
    __attribute__((format(printf, 2, 3)));

/** @brief Push a class name onto the current-class context stack.
 * @param analyzer Analyzer whose context stack is updated.
 * @param class_name Class name to copy onto the stack.
 * @return True on success; false when arguments are NULL, the stack overflows or allocation fails. */
bool semantic_analyzer_push_class_context(SemanticAnalyzer* analyzer, const char* class_name);

/** @brief Pop the innermost class name from the context stack.
 * @param analyzer Analyzer whose context stack is updated; NULL or an empty stack is ignored. */
void semantic_analyzer_pop_class_context(SemanticAnalyzer* analyzer);

/** @brief Set the source file path used for diagnostics and library resolution.
 * @param analyzer Analyzer to update; NULL is ignored.
 * @param file_path Path to resolve and copy, or NULL to clear the stored path and libs path. */
void semantic_analyzer_set_input_file(SemanticAnalyzer* analyzer, const char* file_path);

/** @brief Attach a borrowed compile pipeline used for imported-file registration.
 * @param analyzer Analyzer to update; NULL is ignored.
 * @param pipeline Pipeline pointer borrowed for the analyzer's lifetime, or NULL. */
void semantic_analyzer_set_pipeline(SemanticAnalyzer* analyzer, void* pipeline);

/** @brief Ask the attached pipeline to add an imported source file.
 * @param analyzer Analyzer with a pipeline set via semantic_analyzer_set_pipeline.
 * @param file_path Path of the file to import.
 * @return True when the pipeline accepted the file; false when arguments are NULL, no pipeline is attached,
 *         or the pipeline rejects the path. */
bool semantic_analyzer_register_imported_file(SemanticAnalyzer* analyzer, const char* file_path);

/** @brief Return the innermost class name on the context stack.
 * @param analyzer Analyzer to query.
 * @return Borrowed class name owned by the analyzer, or NULL when the stack is empty. */
const char* semantic_analyzer_get_current_class_context(SemanticAnalyzer* analyzer);

/** @brief Collect exported declarations from an AST and reset report counts to the baseline.
 * @param analyzer Analyzer receiving the exports; NULL is ignored.
 * @param ast AST to scan; NULL is ignored. */
void semantic_analyzer_collect_exports(SemanticAnalyzer* analyzer, ASTNode* ast);

/** @brief Collect namespace declarations without defining their contents.
 * @param analyzer Analyzer receiving the namespace names; NULL is ignored.
 * @param ast AST to scan; NULL is ignored. */
void semantic_analyzer_collect_project_namespaces(SemanticAnalyzer* analyzer, ASTNode* ast);

#endif
