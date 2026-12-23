#ifndef KRT_GENERICS_H
#define KRT_GENERICS_H

#include "SymbolTable.h"
#include "../Parser/Ast.h"
#include <stdbool.h>
#include <pthread.h>

typedef struct GenericParameter {
    char* name;
    struct GenericParameter* next;
} GenericParameter;

typedef struct GenericType {
    char* name;
    GenericParameter* parameters;
    int parameter_count;
    ASTNode* definition;
    SymbolTable* specialized_symbols;
    struct GenericType* next;
} GenericType;

typedef struct GenericRegistry {
    GenericType* types;
    int type_count;
    pthread_mutex_t mutex;
} GenericRegistry;

typedef struct GenericTypeInfo {
    const char* name;
    GenericParameter* parameters;
    int parameter_count;
    ASTNode* declaration;
} GenericTypeInfo;

/** @brief Create a registry owning the registered GenericType nodes. */
GenericRegistry* generics_create_registry(void);
/** @brief Destroy a registry and every GenericType node it owns. */
void generics_destroy_registry(GenericRegistry* registry);

/** @brief Register a generic type, or fill in a missing definition/parameters. */
bool generics_register_type(GenericRegistry* registry, const char* name, GenericParameter* params, int param_count,
                            ASTNode* definition);

/** @brief Look up a generic type and return a borrowed internal pointer.
 *
 * The returned GenericType and its fields remain valid until the registry is
 * destroyed. The registry mutex only serializes its own type list; callers
 * that share a registry across threads must serialize every lookup,
 * registration, instantiation and get_type_info call with an external lock
 * and must not use the borrowed pointer after another thread may have
 * registered or destroyed entries. */
GenericType* generics_lookup_type(GenericRegistry* registry, const char* name);

/** @brief Define the instantiated type name in target_table.
 *
 * Lazily creates GenericType.specialized_symbols; like the other registry
 * APIs this is not safe to run concurrently with another thread on the same
 * shared registry unless the caller holds an external lock. */
bool generics_instantiate_type(GenericRegistry* registry, const char* type_name, const char** type_args, int arg_count,
                               SymbolTable* target_table);

GenericParameter* generics_create_parameter(const char* name);
bool generics_add_parameter(GenericParameter** list, const char* name);
void generics_free_parameters(GenericParameter* params);

/** @brief Report whether a type name is registered. */
bool generics_is_generic_type(GenericRegistry* registry, const char* type_name);
/** @brief Check that every type argument is present and matches the parameter count. */
bool generics_validate_instantiation(GenericType* generic_type, const char** type_args, int arg_count);

/** @brief Build "Base<arg0,arg1>" or return NULL for invalid/NULL arguments. */
const char* generics_build_instantiated_name(const char* base_name, const char** type_args, int arg_count);

/** @brief Return info whose strings and declaration are borrowed from the registry.
 *
 * The info struct is caller-owned, but name, parameters and declaration stay
 * owned by the registry and follow the same external-serialization contract as
 * generics_lookup_type. */
GenericTypeInfo* generics_get_type_info(GenericRegistry* registry, const char* type_name);

#endif
