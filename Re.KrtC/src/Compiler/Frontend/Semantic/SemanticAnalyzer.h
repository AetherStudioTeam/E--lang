#ifndef KRT_SEMANTIC_ANALYZER_H
#define KRT_SEMANTIC_ANALYZER_H

#include "SymbolTable.h"
#include "../Parser/Ast.h"
#include "../../Middle/Ir/Ir.h"
#include "Generics.h"
#include "../CompilerError.h"

typedef struct UsingDirective {
    char* alias;
    char** namespace_path;
    int path_length;
    int is_alias;
} UsingDirective;

typedef struct SemanticTupleBinding {
    ASTNode* node;
    SymbolEntry* symbol;
    KrtSourceType* elements;
    int count;
} SemanticTupleBinding;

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

/* The symbol_table and error_report pointers are borrowed from the analyzer:
 * they stay valid only until semantic_analyzer_destroy or the next
 * semantic_analyzer_analyze call, which resets the report to the baseline
 * collected before analysis. */
typedef struct SemanticAnalysisResult {
    bool success;
    int error_count;
    int warning_count;
    SymbolTable* symbol_table;
    char* error_messages;
    KrtErrorReport* error_report;
} SemanticAnalysisResult;

SemanticAnalyzer* semantic_analyzer_create(void);
void semantic_analyzer_destroy(SemanticAnalyzer* analyzer);
SymbolTable* semantic_analyzer_get_symbol_table(SemanticAnalyzer* analyzer);
SemanticAnalysisResult* semantic_analyzer_analyze(SemanticAnalyzer* analyzer, ASTNode* ast);
typedef struct FunctionAnalysisResult {
    bool success;
    int param_count;
    SymbolEntry* function_symbol;
} FunctionAnalysisResult;
FunctionAnalysisResult semantic_analyzer_analyze_function(SemanticAnalyzer* analyzer, ASTNode* function_node);
bool semantic_analyzer_analyze_statement(SemanticAnalyzer* analyzer, ASTNode* stmt);
bool semantic_analyzer_analyze_expression(SemanticAnalyzer* analyzer, ASTNode* expr);
bool semantic_analyzer_analyze_variable_decl(SemanticAnalyzer* analyzer, ASTNode* var_decl);
bool semantic_analyzer_validate_constraints(SemanticAnalyzer* analyzer, ASTNode* class_decl, const char** type_args,
                                            int arg_count);
bool semantic_analyzer_analyze_generic_instantiation(SemanticAnalyzer* analyzer, const char* base_type,
                                                     const char** type_args, int arg_count);
bool semantic_analyzer_analyze_function_call(SemanticAnalyzer* analyzer, ASTNode* call_expr);
bool semantic_analyzer_analyze_dependencies(SemanticAnalyzer* analyzer);
void semantic_analyzer_add_error(SemanticAnalyzer* analyzer, const char* format, ...)
    __attribute__((format(printf, 2, 3)));
void semantic_analyzer_add_error_at(SemanticAnalyzer* analyzer, ASTNode* node, const char* format, ...)
    __attribute__((format(printf, 3, 4)));
void semantic_analyzer_add_error_ex(SemanticAnalyzer* analyzer, int line, int column, const char* message,
                                    const char* hint);
void semantic_analyzer_add_warning(SemanticAnalyzer* analyzer, const char* format, ...)
    __attribute__((format(printf, 2, 3)));
bool semantic_analyzer_push_class_context(SemanticAnalyzer* analyzer, const char* class_name);
void semantic_analyzer_pop_class_context(SemanticAnalyzer* analyzer);
void semantic_analyzer_set_input_file(SemanticAnalyzer* analyzer, const char* file_path);
void semantic_analyzer_set_pipeline(SemanticAnalyzer* analyzer, void* pipeline);
bool semantic_analyzer_register_imported_file(SemanticAnalyzer* analyzer, const char* file_path);
const char* semantic_analyzer_get_current_class_context(SemanticAnalyzer* analyzer);
void semantic_analyzer_collect_exports(SemanticAnalyzer* analyzer, ASTNode* ast);
/** Collect namespace declarations without defining their contents. */
void semantic_analyzer_collect_project_namespaces(SemanticAnalyzer* analyzer, ASTNode* ast);

#endif
