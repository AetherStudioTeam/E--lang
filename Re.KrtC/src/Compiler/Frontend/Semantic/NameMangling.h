#ifndef KRT_NAME_MANGLING_H
#define KRT_NAME_MANGLING_H

#include "../Parser/Ast.h"

/* Name mangling helpers are stateless and thread-safe. Every function that
 * returns char* allocates with KRT_MALLOC; the caller owns the result and
 * releases it with KRT_FREE. */

/** @brief Initialize name mangling state.
 * @return Always 1 (success); the mangler keeps no global state to initialize. */
int name_mangling_init(void);

/** @brief Release name mangling state.
 * @return Nothing; no-op because the mangler keeps no global state. */
void name_mangling_cleanup(void);

/** @brief Return the immutable ABI encoding of a primitive type token.
 * @param type Token to encode.
 * @return Static string owned by the library (never freed); "x" for unknown tokens. */
const char* KrtMangleTypeName(KrtTokenType type);

/** @brief Build the legacy "Class__member" symbol name.
 * @param class_name Non-NULL class name.
 * @param member_name Non-NULL member name.
 * @return Heap-allocated string owned by the caller (KRT_FREE), or NULL when an argument is NULL or OOM. */
char* name_mangle_simple(const char* class_name, const char* member_name);

/** @brief Build the constructor symbol "Class__0constructor_<count>".
 * @param class_name Non-NULL class name.
 * @param parameter_count Constructor arity.
 * @return Heap-allocated string owned by the caller (KRT_FREE), or NULL on NULL input, formatting overflow or OOM. */
char* name_mangle_constructor(const char* class_name, int parameter_count);

/** @brief Encode a qualified name as "_ZN<len><ns>...<len><name>E".
 * @param namespaces NULL-terminated namespace list, or NULL for none.
 * @param name Non-NULL final name.
 * @return Heap-allocated string owned by the caller (KRT_FREE), or NULL when name is NULL or allocation fails. */
char* name_mangle_names(const char** namespaces, const char* name);

/** @brief Encode a function name with its parameter type codes; zero parameters encode "v".
 * @param namespaces NULL-terminated namespace list, or NULL for none.
 * @param function_name Non-NULL function name.
 * @param param_types Parameter tokens; may be NULL when param_count is zero or negative.
 * @param param_count Number of parameters.
 * @return Heap-allocated string owned by the caller (KRT_FREE), or NULL on invalid input or allocation failure. */
char* name_mangle_function(const char** namespaces, const char* function_name, const KrtTokenType* param_types,
                           int param_count);

/** @brief Encode a class member as a qualified name with the class appended to namespaces.
 * @param namespaces NULL-terminated namespace list, or NULL for none.
 * @param class_name Non-NULL class name.
 * @param member_name Non-NULL member name.
 * @return Heap-allocated string owned by the caller (KRT_FREE), or NULL on invalid input or allocation failure. */
char* name_mangle_class_member(const char** namespaces, const char* class_name, const char* member_name);

#endif
