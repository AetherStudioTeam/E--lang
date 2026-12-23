#ifndef KRT_SYMBOL_TABLE_H
#define KRT_SYMBOL_TABLE_H

#include "Core/Utils/Attributes.h"

#include "../../Middle/Ir/Ir.h"
#include <stdbool.h>

typedef enum {
    SYMBOL_VARIABLE,
    SYMBOL_FUNCTION,
    SYMBOL_TYPE,
    SYMBOL_LABEL,
    SYMBOL_CLASS,
    SYMBOL_FIELD,
    SYMBOL_STATIC_FIELD,
    SYMBOL_NAMESPACE
} SymbolType;

typedef enum { SYMBOL_DECLARED, SYMBOL_DEFINED, SYMBOL_FORWARD_REF } SymbolState;

typedef struct SymbolEntry {
    char* name;
    SymbolType type;
    SymbolState state;
    int is_const;          /* set for `const` declarations; assignment is rejected */
    long const_array_size; /* >=0 when the array length is a known constant */
    int tuple_arity;       /* zero when the tuple size is unknown */
    int is_initialized;    /* locals: whether a value has been assigned yet */
    int was_read;          /* locals: whether the name has been read */
    KrtTokenType access;   /* TOKEN_PUBLIC / TOKEN_PRIVATE / TOKEN_PROTECTED */
    KrtIRValue* ir_value;
    KrtIRFunction* ir_function;
    int stack_offset;
    struct SymbolEntry* next;
    struct SymbolEntry* scope_next;
    struct SymbolEntry* scope_hash_next;
    int declaration_line;
    int definition_line;
    bool is_entry_point;
    bool is_instance_method;
    bool is_array;
    struct SymbolTable* nested_table;
    KrtTokenType value_type;
    KrtSourceType source_type;
    char* class_type_name;
    /* Inheritance: base class name (NULL for none) and the declaration kind
     * (0 = class, 1 = struct, 2 = interface). */
    char* base_class_name;
    ASTNode* class_declaration; /* borrowed while resolving forward base classes */
    int declaration_kind;
} SymbolEntry;

/** Scope level of a symbol table's global scope. */
#define KRT_GLOBAL_SCOPE_LEVEL 0

typedef struct SymbolScope {
    struct SymbolScope* parent;
    struct SymbolTable* owner;
    SymbolEntry* symbols;
    int scope_level;
    SymbolEntry** hash_table;
    int hash_size;
    int symbol_count;
} SymbolScope;

typedef struct SymbolTable {
    SymbolScope* global_scope;
    SymbolScope* current_scope;
    SymbolScope* owned_scope;
    SymbolEntry* detached_entries;
    SymbolEntry** hash_table;
    int hash_size;
    int symbol_count;
    int error_count;
    int destroyed;
    struct SymbolTable* parent_table;
    struct SymbolTable* destroy_next;
} SymbolTable;
SymbolTable* symbol_table_create(void);
void symbol_table_destroy(SymbolTable* table);
/** @brief Push a new scope; returns false and records an error when allocation fails. */
bool symbol_table_push_scope(SymbolTable* table);
void symbol_table_pop_scope(SymbolTable* table);
SymbolEntry* symbol_table_declare(SymbolTable* table, const char* name, SymbolType type, int line);
SymbolEntry* symbol_table_define(SymbolTable* table, const char* name, SymbolType type, int line, void* data);
/** @brief Remove and free a symbol declared in the current scope (rolls back failed declarations). */
void KrtSymbolTableRemoveDeclared(SymbolTable* table, SymbolEntry* symbol);
SymbolEntry* symbol_table_lookup(SymbolTable* table, const char* name);
SymbolEntry* symbol_table_lookup_current_scope(SymbolTable* table, const char* name);
/** @brief Look up a member in its declaring scope, ignoring locals and lexical parents. */
SymbolEntry* KrtSymbolTableLookupMember(SymbolTable* table, const char* name);
SymbolEntry* symbol_table_lookup_scope_chain(SymbolTable* table, const char* name);
bool symbol_table_query_var_type(SymbolTable* table, const char* name, KrtTokenType* out_value_type,
                                 bool* out_is_array);
bool symbol_table_check_undefined(SymbolTable* table);
SymbolEntry* symbol_table_lookup_in_namespace(SymbolTable* table, const char* namespace_name, const char* symbol_name);
const char* symbol_type_to_string(SymbolType type);
const char* symbol_state_to_string(SymbolState state);
void symbol_table_add_error(SymbolTable* table, const char* format, ...) KRT_PRINTF_FORMAT(2, 3);
struct SymbolScope* symbol_table_enter_nested_scope(struct SymbolTable* table, struct SymbolEntry* entry);
void symbol_table_exit_nested_scope(struct SymbolTable* table, struct SymbolScope* previous_scope);

#endif
