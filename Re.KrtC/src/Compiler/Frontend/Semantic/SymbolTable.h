#ifndef KRT_SYMBOL_TABLE_H
#define KRT_SYMBOL_TABLE_H

#include "Core/Utils/Attributes.h"

#include "../../Middle/Ir/Ir.h"
#include <stdbool.h>

/** @brief Kind of symbol stored in a SymbolTable entry. */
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

/** @brief Lifecycle state of a symbol entry. */
typedef enum { SYMBOL_DECLARED, SYMBOL_DEFINED, SYMBOL_FORWARD_REF } SymbolState;

/** @brief One symbol table entry.
 *
 * Entries are owned by the SymbolTable (or SymbolScope) that created them and
 * are freed by symbol_table_destroy, symbol_table_pop_scope or
 * KrtSymbolTableRemoveDeclared. Pointers returned by lookup functions are
 * borrowed and stay valid only until the entry is removed or the table is
 * destroyed. */
typedef struct SymbolEntry {
    /** Symbol name, owned by the entry. */
    char* name;
    /** Symbol kind. */
    SymbolType type;
    /** Declaration/definition state. */
    SymbolState state;
    /* Set for `const` declarations; assignment is rejected. */
    int is_const;
    /* >=0 when the array length is a known constant. */
    long const_array_size;
    /* Zero when the tuple size is unknown. */
    int tuple_arity;
    /* Locals: whether a value has been assigned yet. */
    int is_initialized;
    /* Locals: whether the name has been read. */
    int was_read;
    /* TOKEN_PUBLIC / TOKEN_PRIVATE / TOKEN_PROTECTED. */
    KrtTokenType access;
    /** Lowered IR value for variables, or NULL. */
    KrtIRValue* ir_value;
    /** Lowered IR function for functions, or NULL. */
    KrtIRFunction* ir_function;
    /** Stack slot offset assigned during code generation. */
    int stack_offset;
    /** Next entry in the whole-table hash chain. */
    struct SymbolEntry* next;
    /** Next entry in the declaring scope's symbol list. */
    struct SymbolEntry* scope_next;
    /** Next entry in the declaring scope's hash chain. */
    struct SymbolEntry* scope_hash_next;
    /** Source line of the declaration. */
    int declaration_line;
    /** Source line of the definition, or 0 when undefined. */
    int definition_line;
    /** Non-zero when this symbol is the program entry point. */
    bool is_entry_point;
    /** Non-zero when this function is an instance method. */
    bool is_instance_method;
    /** Non-zero when the symbol denotes an array value. */
    bool is_array;
    /** Nested symbol table for classes and namespaces, owned by the entry. */
    struct SymbolTable* nested_table;
    /** Value token used for variable type queries. */
    KrtTokenType value_type;
    /** Full source type attached to the symbol. */
    KrtSourceType source_type;
    /** Class type name for class-typed symbols, owned by the entry. */
    char* class_type_name;
    /* Inheritance: base class name (NULL for none). */
    char* base_class_name;
    /* Borrowed while resolving forward base classes. */
    ASTNode* class_declaration;
    /* Declaration kind: 0 = class, 1 = struct, 2 = interface. */
    int declaration_kind;
} SymbolEntry;

/** Scope level of a symbol table's global scope. */
#define KRT_GLOBAL_SCOPE_LEVEL 0

/** @brief One lexical scope in a SymbolTable.
 *
 * Scopes form a parent chain; the global scope has a NULL parent and is owned
 * directly by the table. Non-global scopes are owned by the table's
 * owned_scope chain and freed by symbol_table_pop_scope or
 * symbol_table_destroy. */
typedef struct SymbolScope {
    /** Enclosing scope, or NULL for the global scope. */
    struct SymbolScope* parent;
    /** SymbolTable that owns this scope. */
    struct SymbolTable* owner;
    /** Newest-first list of symbols declared in this scope. */
    SymbolEntry* symbols;
    /** Nesting depth; 0 for the global scope. */
    int scope_level;
    /** Hash buckets indexing this scope's symbols. */
    SymbolEntry** hash_table;
    /** Number of buckets in hash_table. */
    int hash_size;
    /** Number of symbols declared in this scope. */
    int symbol_count;
} SymbolScope;

/** @brief Lexical symbol table with a scope chain and whole-table index.
 *
 * Create with symbol_table_create and release with symbol_table_destroy.
 * Lookup functions return borrowed pointers owned by the table; callers must
 * not free them. The table is not thread-safe. */
typedef struct SymbolTable {
    /** Root scope created with the table. */
    SymbolScope* global_scope;
    /** Active scope used by declare/define and current-scope lookup. */
    SymbolScope* current_scope;
    /** Newest non-global scope owned by this table, or global_scope. */
    SymbolScope* owned_scope;
    /** Entries whose nested tables are still referenced by other aliases. */
    SymbolEntry* detached_entries;
    /** Whole-table hash index across all scopes. */
    SymbolEntry** hash_table;
    /** Number of buckets in hash_table. */
    int hash_size;
    /** Number of symbols across all scopes. */
    int symbol_count;
    /** Number of errors recorded through symbol_table_add_error. */
    int error_count;
    /** Non-zero once symbol_table_destroy has started. */
    int destroyed;
    /** Lexical parent table for nested/class tables, or NULL. */
    struct SymbolTable* parent_table;
    /** Link used while destroying aliased tables. */
    struct SymbolTable* destroy_next;
} SymbolTable;

/** @brief Create a table with an empty global scope.
 * @return New table owned by the caller (release with symbol_table_destroy), or NULL on allocation failure. */
SymbolTable* symbol_table_create(void);

/** @brief Destroy a table, its scopes, entries and nested tables.
 * @param table Table to destroy; NULL or an already destroyed table is ignored. */
void symbol_table_destroy(SymbolTable* table);

/** @brief Push a new child scope and make it current.
 * @param table Table to update.
 * @return True on success; false when table is NULL, has no active scope, or allocation fails (an error is
 *         recorded via symbol_table_add_error and current_scope is unchanged). */
bool symbol_table_push_scope(SymbolTable* table);

/** @brief Pop the current scope, freeing its entries and nested tables.
 *
 * The global scope is never popped.
 * @param table Table to update; NULL is ignored. */
void symbol_table_pop_scope(SymbolTable* table);

/** @brief Declare a symbol in the current scope.
 *
 * An existing SYMBOL_DECLARED entry of the same type in the current scope is
 * returned; a conflicting declaration records an error.
 * @param table Table to update.
 * @param name Non-NULL symbol name.
 * @param type Symbol kind.
 * @param line Source line for diagnostics.
 * @return Borrowed entry owned by the table, or NULL on conflict or allocation failure. */
SymbolEntry* symbol_table_declare(SymbolTable* table, const char* name, SymbolType type, int line);

/** @brief Define a symbol in the current scope, creating a declared entry when absent.
 *
 * Existing declared entries of the same type are promoted to SYMBOL_DEFINED;
 * redefining or changing the type records an error.
 * @param table Table to update.
 * @param name Non-NULL symbol name.
 * @param type Symbol kind.
 * @param line Source line for diagnostics.
 * @param data Optional IR value/function pointer stored for variables/functions.
 * @return Borrowed entry owned by the table, or NULL on conflict or allocation failure. */
SymbolEntry* symbol_table_define(SymbolTable* table, const char* name, SymbolType type, int line, void* data);

/** @brief Remove and free a symbol declared in the current scope (rolls back failed declarations).
 * @param table Table owning the symbol.
 * @param symbol Entry to remove; entries not found in the current scope are still freed. */
void KrtSymbolTableRemoveDeclared(SymbolTable* table, SymbolEntry* symbol);

/** @brief Look up a name in the whole-table index across all scopes.
 * @param table Table to search.
 * @param name Symbol name.
 * @return Borrowed entry owned by the table, or NULL when not found. */
SymbolEntry* symbol_table_lookup(SymbolTable* table, const char* name);

/** @brief Look up a name only in the current scope (no parent scopes).
 * @param table Table to search.
 * @param name Symbol name.
 * @return Borrowed entry owned by the table, or NULL when not found in the current scope. */
SymbolEntry* symbol_table_lookup_current_scope(SymbolTable* table, const char* name);

/** @brief Look up a member in its declaring scope, ignoring locals and lexical parents.
 *
 * Searches the table's global scope only.
 * @param table Table to search.
 * @param name Member name.
 * @return Borrowed entry owned by the table, or NULL when not found. */
SymbolEntry* KrtSymbolTableLookupMember(SymbolTable* table, const char* name);

/** @brief Look up a name along the lexical scope chain, walking parent scopes and parent tables.
 *
 * Sibling scopes are never consulted; at most 64 parent tables are walked.
 * @param table Table to search.
 * @param name Symbol name.
 * @return Borrowed entry owned by the table, or NULL when not found. */
SymbolEntry* symbol_table_lookup_scope_chain(SymbolTable* table, const char* name);

/** @brief Query a variable's value token and array flag along the scope chain.
 * @param table Table to search.
 * @param name Variable name.
 * @param out_value_type Optional output receiving the value token.
 * @param out_is_array Optional output receiving the array flag.
 * @return True when the symbol was found; false otherwise (outputs are left untouched). */
bool symbol_table_query_var_type(SymbolTable* table, const char* name, KrtTokenType* out_value_type,
                                 bool* out_is_array);

/** @brief Report every entry still in SYMBOL_DECLARED state as undefined.
 * @param table Table to check.
 * @return True when all entries are defined; false when any declared-only entry was reported or table is NULL. */
bool symbol_table_check_undefined(SymbolTable* table);

/** @brief Look up a symbol inside a namespace or class nested table.
 * @param table Table containing the namespace/class entry.
 * @param namespace_name Non-NULL namespace or class name.
 * @param symbol_name Non-NULL symbol name.
 * @return Borrowed entry from the nested table, or NULL when the namespace/class or symbol is missing (a missing
 *         namespace/class records an error). */
SymbolEntry* symbol_table_lookup_in_namespace(SymbolTable* table, const char* namespace_name, const char* symbol_name);

/** @brief Return a human-readable label for a symbol kind.
 * @param type Symbol kind.
 * @return Static string owned by the library; never freed. */
const char* symbol_type_to_string(SymbolType type);

/** @brief Return a human-readable label for a symbol state.
 * @param state Symbol state.
 * @return Static string owned by the library; never freed. */
const char* symbol_state_to_string(SymbolState state);

/** @brief Record a symbol table error and print it through KrtError.
 * @param table Table receiving the error; NULL is ignored.
 * @param format printf-style message format.
 * @return Nothing; increments table->error_count. */
void symbol_table_add_error(SymbolTable* table, const char* format, ...) KRT_PRINTF_FORMAT(2, 3);

/** @brief Enter a symbol's nested table scope, creating the nested table on first use.
 * @param table Table whose current scope is saved.
 * @param entry Entry owning the nested table.
 * @return Previous current scope to pass to symbol_table_exit_nested_scope, or NULL when arguments are NULL or the
 *         nested table cannot be created. */
struct SymbolScope* symbol_table_enter_nested_scope(struct SymbolTable* table, struct SymbolEntry* entry);

/** @brief Restore the scope saved by symbol_table_enter_nested_scope.
 * @param table Table to restore.
 * @param previous_scope Scope returned by symbol_table_enter_nested_scope; NULL leaves the current scope unchanged. */
void symbol_table_exit_nested_scope(struct SymbolTable* table, struct SymbolScope* previous_scope);

#endif
