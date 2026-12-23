#ifndef KRT_NAME_MANGLING_H
#define KRT_NAME_MANGLING_H

#include "../Parser/Ast.h"

int name_mangling_init(void);

void name_mangling_cleanup(void);

/** @brief Return the immutable ABI encoding of a primitive type token. */
const char* KrtMangleTypeName(KrtTokenType type);

char* name_mangle_simple(const char* class_name, const char* member_name);

char* name_mangle_constructor(const char* class_name, int parameter_count);

char* name_mangle_names(const char** namespaces, const char* name);

char* name_mangle_function(const char** namespaces, const char* function_name, const KrtTokenType* param_types,
                           int param_count);

char* name_mangle_class_member(const char** namespaces, const char* class_name, const char* member_name);

#endif
