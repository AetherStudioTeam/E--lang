#ifndef KRT_GENERICS_H
#define KRT_GENERICS_H

#include "SymbolTable.h"
#include "../Parser/Ast.h"
#include <stdbool.h>
#include <pthread.h>

/** @brief One template parameter name in a GenericType parameter list.
 *
 * Nodes are heap-allocated and owned by the list or registry that holds them;
 * release a detached list with generics_free_parameters. */
typedef struct GenericParameter {
    /** Parameter name, owned by the node. */
    char* name;
    /** Next parameter in the list, or NULL. */
    struct GenericParameter* next;
} GenericParameter;

/** @brief One registered generic type definition.
 *
 * Owned by its GenericRegistry; `name` and `parameters` are released by
 * generics_destroy_registry, `definition` is borrowed from the AST, and
 * `specialized_symbols` is an owned symbol table when non-NULL. */
typedef struct GenericType {
    /** Registered type name, owned by the node. */
    char* name;
    /** Owned parameter list, or NULL. */
    GenericParameter* parameters;
    /** Number of entries in parameters. */
    int parameter_count;
    /** Borrowed AST declaration, or NULL when not yet supplied. */
    ASTNode* definition;
    /** Lazily created symbol table for specializations, owned by the node. */
    SymbolTable* specialized_symbols;
    /** Next registered type, or NULL. */
    struct GenericType* next;
} GenericType;

/** @brief Registry of generic type definitions.
 *
 * Create with generics_create_registry and destroy with
 * generics_destroy_registry. The mutex only guards the type list; callers
 * sharing a registry across threads must serialize compound operations
 * externally (see generics_lookup_type). */
typedef struct GenericRegistry {
    /** Head of the owned GenericType list. */
    GenericType* types;
    /** Number of registered types. */
    int type_count;
    /** Mutex guarding the type list. */
    pthread_mutex_t mutex;
} GenericRegistry;

/** @brief Borrowed view of a registered generic type.
 *
 * The struct itself is heap-allocated by generics_get_type_info and owned by
 * the caller (release with KRT_FREE); all fields point into the registry and
 * remain valid only while the registry is alive and unmodified. */
typedef struct GenericTypeInfo {
    /** Borrowed registered type name. */
    const char* name;
    /** Borrowed parameter list owned by the registry. */
    GenericParameter* parameters;
    /** Number of parameters. */
    int parameter_count;
    /** Borrowed AST declaration, or NULL. */
    ASTNode* declaration;
} GenericTypeInfo;

/** @brief Create a registry owning the registered GenericType nodes.
 * @return New registry owned by the caller (release with generics_destroy_registry), or NULL on failure. */
GenericRegistry* generics_create_registry(void);

/** @brief Destroy a registry and every GenericType node it owns.
 * @param registry Registry to destroy; NULL is ignored. */
void generics_destroy_registry(GenericRegistry* registry);

/** @brief Register a generic type, or fill in a missing definition/parameters.
 *
 * On success the registry takes ownership of `params` when it stores them (a
 * new type or an existing type without parameters); on failure the caller
 * keeps ownership. `definition` is always borrowed.
 * @param registry Registry to update.
 * @param name Non-NULL type name.
 * @param params Optional parameter list; required when param_count is positive.
 * @param param_count Number of parameters; must not be negative.
 * @param definition Optional borrowed AST declaration.
 * @return True when the type is registered; false on invalid arguments or allocation failure. */
bool generics_register_type(GenericRegistry* registry, const char* name, GenericParameter* params, int param_count,
                            ASTNode* definition);

/** @brief Look up a generic type and return a borrowed internal pointer.
 *
 * The returned GenericType and its fields remain valid until the registry is
 * destroyed. The registry mutex only serializes its own type list; callers
 * that share a registry across threads must serialize every lookup,
 * registration, instantiation and get_type_info call with an external lock
 * and must not use the borrowed pointer after another thread may have
 * registered or destroyed entries.
 * @param registry Registry to search.
 * @param name Type name to look up.
 * @return Borrowed GenericType owned by the registry, or NULL when not found. */
GenericType* generics_lookup_type(GenericRegistry* registry, const char* name);

/** @brief Define the instantiated type name in target_table.
 *
 * Lazily creates GenericType.specialized_symbols; like the other registry
 * APIs this is not safe to run concurrently with another thread on the same
 * shared registry unless the caller holds an external lock.
 * @param registry Registry holding the generic type.
 * @param type_name Registered generic type name.
 * @param type_args Type argument names; must contain arg_count non-NULL entries.
 * @param arg_count Number of type arguments; must be positive.
 * @param target_table Symbol table receiving the instantiated type symbol.
 * @return True when the instantiated type is defined (or already present); false on invalid arguments or failure. */
bool generics_instantiate_type(GenericRegistry* registry, const char* type_name, const char** type_args, int arg_count,
                               SymbolTable* target_table);

/** @brief Allocate a standalone parameter node with a copied name.
 * @param name Non-NULL parameter name.
 * @return Owned node (release with generics_free_parameters), or NULL when name is NULL or allocation fails. */
GenericParameter* generics_create_parameter(const char* name);

/** @brief Append a parameter with a copied name to *list.
 * @param list Non-NULL list head pointer; *list may be NULL.
 * @param name Non-NULL parameter name.
 * @return True on success; false when list/name is NULL or allocation fails (the list is unchanged). */
bool generics_add_parameter(GenericParameter** list, const char* name);

/** @brief Free a parameter list and every name it owns.
 * @param params List to free; NULL is ignored. */
void generics_free_parameters(GenericParameter* params);

/** @brief Report whether a type name is registered.
 * @param registry Registry to search.
 * @param type_name Type name to look up.
 * @return True when a matching GenericType exists; false otherwise. */
bool generics_is_generic_type(GenericRegistry* registry, const char* type_name);

/** @brief Check that every type argument is present and matches the parameter count.
 * @param generic_type Generic type whose parameter count is checked.
 * @param type_args Type argument names; may be NULL only when arg_count is 0.
 * @param arg_count Number of type arguments.
 * @return True when arg_count matches parameter_count and every argument is non-NULL; false otherwise. */
bool generics_validate_instantiation(GenericType* generic_type, const char** type_args, int arg_count);

/** @brief Build "Base<arg0,arg1>" or return NULL for invalid/NULL arguments.
 * @param base_name Non-NULL base type name.
 * @param type_args Type argument names; must contain arg_count non-NULL entries.
 * @param arg_count Number of type arguments; must be positive.
 * @return Heap-allocated string owned by the caller (release with KRT_FREE), or NULL on invalid input or OOM. */
const char* generics_build_instantiated_name(const char* base_name, const char** type_args, int arg_count);

/** @brief Return info whose strings and declaration are borrowed from the registry.
 *
 * The info struct is caller-owned, but name, parameters and declaration stay
 * owned by the registry and follow the same external-serialization contract as
 * generics_lookup_type.
 * @param registry Registry to search.
 * @param type_name Type name to look up.
 * @return Caller-owned GenericTypeInfo (release with KRT_FREE), or NULL when not found or allocation fails. */
GenericTypeInfo* generics_get_type_info(GenericRegistry* registry, const char* type_name);

#endif
