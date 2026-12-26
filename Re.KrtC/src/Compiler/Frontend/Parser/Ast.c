#include "Ast.h"
#include "Core/Utils/KrtCommon.h"
#include "Accelerator.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

ASTNode* ast_create_node(ASTNodeType type, int line, int col) {
    return ast_create_node_arena(type, line, col, NULL);
}

ASTNode* ast_create_node_arena(ASTNodeType type, int line, int col, KrtArena* arena) {
    ASTNode* node;
    if (arena) {
        node = (ASTNode*)KrtArenaAlloc(arena, sizeof(ASTNode));
    } else {
        node = (ASTNode*)KRT_MALLOC(sizeof(ASTNode));
    }

    if (!node) {
        return NULL;
    }
    memset(node, 0, sizeof(*node));
    node->type = type;
    node->line = line;
    node->col = col;
    node->is_arena_allocated = (arena != NULL) ? 1 : 0;

    return node;
}

#include "AstClone.inc"

static void free_string_array(char** arr, int count) {
    if (!arr) {
        return;
    }
    for (int i = 0; i < count; i++) {
        KRT_FREE(arr[i]);
    }
    KRT_FREE(arr);
}

static void free_ast_node_array(ASTNode** nodes, int count) {
    if (!nodes) {
        return;
    }
    for (int i = 0; i < count; i++) {
        ast_destroy_node(nodes[i]);
    }
    KRT_FREE(nodes);
}

static void free_source_type_fields(KrtSourceType* type) {
    if (!type) {
        return;
    }
    if (type->type_name) {
        KRT_FREE(type->type_name);
    }
    if (type->function) {
        free_source_type_fields(&type->function->result);
        if (type->function->parameters) {
            for (int i = 0; i < type->function->parameter_count; i++) {
                free_source_type_fields(&type->function->parameters[i]);
            }
            KRT_FREE(type->function->parameters);
        }
        KRT_FREE(type->function);
    }
}

static void free_function_decl_data(const char* name, char** parameters, int param_count, KrtTokenType* param_types,
                                    int* param_is_params, int* param_is_nullable, int* param_is_array,
                                    ASTNode** param_default_values, ASTNode* body) {
    if (name) {
        KRT_FREE((void*)name);
    }
    free_string_array(parameters, param_count);
    if (param_types) {
        KRT_FREE(param_types);
    }
    if (param_is_params) {
        KRT_FREE(param_is_params);
    }
    if (param_is_nullable) {
        KRT_FREE(param_is_nullable);
    }
    if (param_is_array) {
        KRT_FREE(param_is_array);
    }
    free_ast_node_array(param_default_values, param_count);
    if (body) {
        ast_destroy_node(body);
    }
}

static bool destroy_declaration_node(ASTNode* node) {
    switch (node->type) {
    case AST_FUNCTION_DECLARATION:
    case AST_ASYNC_FUNCTION:
        free_function_decl_data(node->data.function_decl.name, node->data.function_decl.parameters,
                                node->data.function_decl.parameter_count, node->data.function_decl.parameter_types,
                                node->data.function_decl.parameter_is_params,
                                node->data.function_decl.parameter_is_nullable,
                                node->data.function_decl.parameter_is_array,
                                node->data.function_decl.parameter_default_values, node->data.function_decl.body);
        if (node->data.function_decl.base_initializer) {
            ast_destroy_node(node->data.function_decl.base_initializer);
            node->data.function_decl.base_initializer = NULL;
        }
        return true;
    case AST_STATIC_FUNCTION_DECLARATION:
        free_function_decl_data(
            node->data.static_function_decl.name, node->data.static_function_decl.parameters,
            node->data.static_function_decl.parameter_count, node->data.static_function_decl.parameter_types,
            node->data.static_function_decl.parameter_is_params, node->data.static_function_decl.parameter_is_nullable,
            node->data.static_function_decl.parameter_is_array,
            node->data.static_function_decl.parameter_default_values, node->data.static_function_decl.body);
        return true;
    case AST_VARIABLE_DECLARATION:
    case AST_STATIC_VARIABLE_DECLARATION:
        if (node->data.variable_decl.name) {
            KRT_FREE(node->data.variable_decl.name);
        }
        if (node->data.variable_decl.value) {
            ast_destroy_node(node->data.variable_decl.value);
        }
        if (node->data.variable_decl.array_size) {
            ast_destroy_node(node->data.variable_decl.array_size);
        }
        if (node->data.variable_decl.template_instantiation_type) {
            KRT_FREE(node->data.variable_decl.template_instantiation_type);
        }
        return true;
    case AST_CLASS_DECLARATION:
        if (node->data.class_decl.name) {
            KRT_FREE(node->data.class_decl.name);
        }
        ast_destroy_node(node->data.class_decl.body);
        if (node->data.class_decl.base_class) {
            ast_destroy_node(node->data.class_decl.base_class);
        }
        free_string_array(node->data.class_decl.template_params, node->data.class_decl.template_param_count);
        free_ast_node_array(node->data.class_decl.constraints, node->data.class_decl.constraint_count);
        return true;
    case AST_CONSTRUCTOR_DECLARATION:
        free_string_array(node->data.constructor_decl.parameters, node->data.constructor_decl.parameter_count);
        if (node->data.constructor_decl.parameter_types) {
            KRT_FREE(node->data.constructor_decl.parameter_types);
        }
        ast_destroy_node(node->data.constructor_decl.body);
        free_ast_node_array(node->data.constructor_decl.base_arguments,
                            node->data.constructor_decl.base_argument_count);
        return true;
    case AST_DESTRUCTOR_DECLARATION:
        if (node->data.destructor_decl.class_name) {
            KRT_FREE(node->data.destructor_decl.class_name);
        }
        ast_destroy_node(node->data.destructor_decl.body);
        return true;
    case AST_PROPERTY_DECLARATION:
        if (node->data.property_decl.name) {
            KRT_FREE(node->data.property_decl.name);
        }
        if (node->data.property_decl.getter) {
            ast_destroy_node(node->data.property_decl.getter);
        }
        if (node->data.property_decl.setter) {
            ast_destroy_node(node->data.property_decl.setter);
        }
        if (node->data.property_decl.initial_value) {
            ast_destroy_node(node->data.property_decl.initial_value);
        }
        free_ast_node_array(node->data.property_decl.attributes, node->data.property_decl.attribute_count);
        if (node->data.property_decl.backing_field_name) {
            KRT_FREE(node->data.property_decl.backing_field_name);
        }
        return true;
    case AST_PROPERTY_GETTER:
        if (node->data.property_getter.body) {
            ast_destroy_node(node->data.property_getter.body);
        }
        return true;
    case AST_PROPERTY_SETTER:
        if (node->data.property_setter.value_param_name) {
            KRT_FREE(node->data.property_setter.value_param_name);
        }
        if (node->data.property_setter.body) {
            ast_destroy_node(node->data.property_setter.body);
        }
        return true;
    case AST_DELEGATE_DECLARATION:
    case AST_DELEGATE_TYPE:
        if (node->data.delegate_decl.name) {
            KRT_FREE(node->data.delegate_decl.name);
        }
        free_string_array(node->data.delegate_decl.parameters, node->data.delegate_decl.parameter_count);
        if (node->data.delegate_decl.parameter_types) {
            KRT_FREE(node->data.delegate_decl.parameter_types);
        }
        return true;
    case AST_NAMESPACE_DECLARATION:
        if (node->data.namespace_decl.name) {
            KRT_FREE(node->data.namespace_decl.name);
        }
        ast_destroy_node(node->data.namespace_decl.body);
        return true;
    case AST_TEMPLATE_DECLARATION:
        free_ast_node_array(node->data.template_decl.parameters, node->data.template_decl.parameter_count);
        free_ast_node_array(node->data.template_decl.constraints, node->data.template_decl.constraint_count);
        ast_destroy_node(node->data.template_decl.declaration);
        return true;
    case AST_TEMPLATE_PARAMETER:
        if (node->data.template_param.param_name) {
            KRT_FREE(node->data.template_param.param_name);
        }
        return true;
    case AST_TEMPLATE_INSTANTIATION:
        if (node->data.template_instantiation.name) {
            KRT_FREE(node->data.template_instantiation.name);
        }
        free_string_array(node->data.template_instantiation.type_args,
                          node->data.template_instantiation.type_arg_count);
        free_ast_node_array(node->data.template_instantiation.args, node->data.template_instantiation.arg_count);
        return true;
    case AST_GENERIC_TYPE:
        if (node->data.generic_type.type_name) {
            KRT_FREE(node->data.generic_type.type_name);
        }
        return true;
    case AST_GENERIC_CONSTRAINT:
        if (node->data.generic_constraint.param_name) {
            KRT_FREE(node->data.generic_constraint.param_name);
        }
        if (node->data.generic_constraint.constraint_type) {
            KRT_FREE(node->data.generic_constraint.constraint_type);
        }
        if (node->data.generic_constraint.interface_constraint) {
            ast_destroy_node(node->data.generic_constraint.interface_constraint);
        }
        return true;
    case AST_OPERATOR_OVERLOAD:
        if (node->data.operator_overload.operator_name) {
            KRT_FREE(node->data.operator_overload.operator_name);
        }
        if (node->data.operator_overload.body) {
            ast_destroy_node(node->data.operator_overload.body);
        }
        return true;
    case AST_USING_DIRECTIVE:
        if (node->data.using_directive.alias) {
            KRT_FREE(node->data.using_directive.alias);
        }
        free_string_array(node->data.using_directive.namespace_path, node->data.using_directive.path_length);
        return true;
    case AST_NAMESPACE_IMPORT:
        if (node->data.namespace_import.namespace_name) {
            KRT_FREE(node->data.namespace_import.namespace_name);
        }
        return true;
    case AST_QUALIFIED_NAME:
        free_string_array(node->data.qualified_name.parts, node->data.qualified_name.part_count);
        return true;
    case AST_ATTRIBUTE:
        if (node->data.attribute.name) {
            KRT_FREE(node->data.attribute.name);
        }
        free_ast_node_array(node->data.attribute.arguments, node->data.attribute.argument_count);
        if (node->data.attribute.named_arguments) {
            ast_destroy_node(node->data.attribute.named_arguments);
        }
        return true;
    case AST_ATTRIBUTE_LIST:
        if (node->data.attribute_list.attributes) {
            for (int i = 0; i < node->data.attribute_list.attribute_count; i++) {
                ast_destroy_node(node->data.attribute_list.attributes[i]);
            }
            KRT_FREE(node->data.attribute_list.attributes);
        }
        if (node->data.attribute_list.target) {
            ast_destroy_node(node->data.attribute_list.target);
        }
        return true;
    case AST_LAMBDA_EXPRESSION:
        free_string_array(node->data.lambda_expr.parameters, node->data.lambda_expr.parameter_count);
        if (node->data.lambda_expr.parameter_types) {
            for (int i = 0; i < node->data.lambda_expr.parameter_count; i++) {
                free_source_type_fields(&node->data.lambda_expr.parameter_types[i]);
            }
            KRT_FREE(node->data.lambda_expr.parameter_types);
        }
        free_string_array(node->data.lambda_expr.captures, node->data.lambda_expr.capture_count);
        if (node->data.lambda_expr.capture_types) {
            for (int i = 0; i < node->data.lambda_expr.capture_count; i++) {
                free_source_type_fields(&node->data.lambda_expr.capture_types[i]);
            }
            KRT_FREE(node->data.lambda_expr.capture_types);
        }
        if (node->data.lambda_expr.body) {
            ast_destroy_node(node->data.lambda_expr.body);
        }
        if (node->data.lambda_expr.expression) {
            ast_destroy_node(node->data.lambda_expr.expression);
        }
        return true;
    case AST_POINTER_TYPE:
        return true;
    case AST_NULLABLE_TYPE:
        if (node->data.nullable_type.type_expr) {
            ast_destroy_node(node->data.nullable_type.type_expr);
        }
        return true;
    case AST_TUPLE_TYPE:
        if (node->data.tuple_type.element_types) {
            for (int i = 0; i < node->data.tuple_type.element_count; i++) {
                free_source_type_fields(&node->data.tuple_type.element_types[i]);
            }
            KRT_FREE(node->data.tuple_type.element_types);
        }
        return true;
    default:
        return false;
    }
}

static bool destroy_statement_node(ASTNode* node) {
    switch (node->type) {
    case AST_PROGRAM:
    case AST_BLOCK:
        free_ast_node_array(node->data.block.statements, node->data.block.statement_count);
        return true;
    case AST_IF_STATEMENT:
        ast_destroy_node(node->data.if_stmt.condition);
        ast_destroy_node(node->data.if_stmt.then_branch);
        ast_destroy_node(node->data.if_stmt.else_branch);
        return true;
    case AST_WHILE_STATEMENT:
        ast_destroy_node(node->data.while_stmt.condition);
        ast_destroy_node(node->data.while_stmt.body);
        return true;
    case AST_DO_WHILE_STATEMENT:
        ast_destroy_node(node->data.do_while_stmt.body);
        ast_destroy_node(node->data.do_while_stmt.condition);
        return true;
    case AST_FOR_STATEMENT:
        ast_destroy_node(node->data.for_stmt.init);
        ast_destroy_node(node->data.for_stmt.condition);
        ast_destroy_node(node->data.for_stmt.increment);
        ast_destroy_node(node->data.for_stmt.body);
        return true;
    case AST_FOREACH_STATEMENT:
        if (node->data.foreach_stmt.var_name) {
            KRT_FREE(node->data.foreach_stmt.var_name);
        }
        ast_destroy_node(node->data.foreach_stmt.iterable);
        ast_destroy_node(node->data.foreach_stmt.body);
        return true;
    case AST_RETURN_STATEMENT:
        ast_destroy_node(node->data.return_stmt.value);
        return true;
    case AST_PRINT_STATEMENT:
        free_ast_node_array(node->data.print_stmt.values, node->data.print_stmt.value_count);
        return true;
    case AST_SWITCH_STATEMENT:
        ast_destroy_node(node->data.switch_stmt.expression);
        for (int sci = 0; sci < node->data.switch_stmt.case_count; sci++) {
            ast_destroy_node(node->data.switch_stmt.cases[sci]);
        }
        if (node->data.switch_stmt.cases) {
            KRT_FREE(node->data.switch_stmt.cases);
        }
        ast_destroy_node(node->data.switch_stmt.default_case);
        return true;
    case AST_CASE_CLAUSE:
        ast_destroy_node(node->data.case_clause.value);
        for (int cci = 0; cci < node->data.case_clause.statement_count; cci++) {
            ast_destroy_node(node->data.case_clause.statements[cci]);
        }
        if (node->data.case_clause.statements) {
            KRT_FREE(node->data.case_clause.statements);
        }
        return true;
    case AST_DEFAULT_CLAUSE:
        free_ast_node_array(node->data.default_clause.statements, node->data.default_clause.statement_count);
        return true;
    case AST_BREAK_STATEMENT:
        ast_destroy_node(node->data.break_stmt.value);
        if (node->data.break_stmt.resolved_class_name) {
            KRT_FREE(node->data.break_stmt.resolved_class_name);
        }
        return true;
    case AST_CONTINUE_STATEMENT:
        ast_destroy_node(node->data.continue_stmt.value);
        return true;
    case AST_DELETE_STATEMENT:
        ast_destroy_node(node->data.delete_stmt.value);
        if (node->data.delete_stmt.resolved_class_name) {
            KRT_FREE(node->data.delete_stmt.resolved_class_name);
        }
        return true;
    case AST_TRY_STATEMENT:
        ast_destroy_node(node->data.try_stmt.try_block);
        free_ast_node_array(node->data.try_stmt.catch_clauses, node->data.try_stmt.catch_clause_count);
        ast_destroy_node(node->data.try_stmt.finally_clause);
        return true;
    case AST_CATCH_CLAUSE:
        if (node->data.catch_clause.exception_type) {
            KRT_FREE(node->data.catch_clause.exception_type);
        }
        if (node->data.catch_clause.exception_var) {
            KRT_FREE(node->data.catch_clause.exception_var);
        }
        ast_destroy_node(node->data.catch_clause.catch_block);
        return true;
    case AST_FINALLY_CLAUSE:
        ast_destroy_node(node->data.finally_clause.finally_block);
        return true;
    case AST_THROW_STATEMENT:
        ast_destroy_node(node->data.throw_stmt.exception_expr);
        return true;
    case AST_USING_STATEMENT:
        if (node->data.using_stmt.resource) {
            ast_destroy_node(node->data.using_stmt.resource);
        }
        if (node->data.using_stmt.body) {
            ast_destroy_node(node->data.using_stmt.body);
        }
        return true;
    case AST_UNSAFE_CALL:
        if (node->data.unsafe_call.expression) {
            ast_destroy_node(node->data.unsafe_call.expression);
        }
        if (node->data.unsafe_call.permissions) {
            for (int i = 0; i < node->data.unsafe_call.permission_count; i++) {
                KRT_FREE(node->data.unsafe_call.permissions[i]);
            }
            KRT_FREE(node->data.unsafe_call.permissions);
        }
        return true;
    case AST_POINT_BLOCK:
        if (node->data.point_block.body) {
            ast_destroy_node(node->data.point_block.body);
        }
        return true;
    case AST_FIXED_STATEMENT:
        if (node->data.fixed_statement.variable_name) {
            KRT_FREE(node->data.fixed_statement.variable_name);
        }
        if (node->data.fixed_statement.expression) {
            ast_destroy_node(node->data.fixed_statement.expression);
        }
        if (node->data.fixed_statement.body) {
            ast_destroy_node(node->data.fixed_statement.body);
        }
        return true;
    case AST_LOCK_STATEMENT:
        if (node->data.lock_stmt.lock_object) {
            ast_destroy_node(node->data.lock_stmt.lock_object);
        }
        if (node->data.lock_stmt.body) {
            ast_destroy_node(node->data.lock_stmt.body);
        }
        return true;
    case AST_YIELD_RETURN:
        if (node->data.yield_return.value) {
            ast_destroy_node(node->data.yield_return.value);
        }
        return true;
    case AST_YIELD_BREAK:
        return true;
    case AST_ASSIGNMENT:
        if (node->data.assignment.name) {
            KRT_FREE(node->data.assignment.name);
        }
        ast_destroy_node(node->data.assignment.value);
        return true;
    case AST_ARRAY_ASSIGNMENT:
        ast_destroy_node(node->data.array_assignment.array);
        ast_destroy_node(node->data.array_assignment.index);
        ast_destroy_node(node->data.array_assignment.value);
        return true;
    case AST_COMPOUND_ASSIGNMENT:
        if (node->data.compound_assignment.name) {
            KRT_FREE(node->data.compound_assignment.name);
        }
        ast_destroy_node(node->data.compound_assignment.value);
        return true;
    case AST_ARRAY_COMPOUND_ASSIGNMENT:
        ast_destroy_node(node->data.array_compound_assignment.array);
        ast_destroy_node(node->data.array_compound_assignment.index);
        ast_destroy_node(node->data.array_compound_assignment.value);
        return true;
    case AST_POINTER_ASSIGNMENT:
        ast_destroy_node(node->data.pointer_assignment.pointer);
        ast_destroy_node(node->data.pointer_assignment.value);
        return true;
    case AST_ACCESS_MODIFIER:
        ast_destroy_node(node->data.access_modifier.member);
        return true;
    case AST_THIS:
    case AST_BASE:
    case AST_NULL:
    case AST_NUMBER:
    case AST_CHAR_LITERAL:
    case AST_BOOLEAN:
    case AST_PATTERN_WILDCARD:
        return true;
    default:
        return false;
    }
}

static bool destroy_expression_node(ASTNode* node) {
    switch (node->type) {
    case AST_STRING:
        if (node->data.string_value) {
            KRT_FREE(node->data.string_value);
        }
        return true;
    case AST_IDENTIFIER:
        if (node->data.identifier_name) {
            KRT_FREE(node->data.identifier_name);
        }
        return true;
    case AST_BINARY_OPERATION:
        ast_destroy_node(node->data.binary_op.left);
        ast_destroy_node(node->data.binary_op.right);
        return true;
    case AST_UNARY_OPERATION:
        ast_destroy_node(node->data.unary_op.operand);
        return true;
    case AST_TERNARY_OPERATION:
        ast_destroy_node(node->data.ternary_op.condition);
        ast_destroy_node(node->data.ternary_op.true_value);
        ast_destroy_node(node->data.ternary_op.false_value);
        return true;
    case AST_CALL:
        if (node->data.call.name) {
            /* The semantic pass advances the pointer past "global::" in
             * place; free the original allocation. */
            char* allocated = node->data.call.name;
            if (node->data.call.is_global_scope) {
                allocated -= 8;
            }
            KRT_FREE(allocated);
        }
        free_ast_node_array(node->data.call.arguments, node->data.call.argument_count);
        free_string_array(node->data.call.argument_names, node->data.call.argument_count);
        if (node->data.call.object) {
            ast_destroy_node(node->data.call.object);
        }
        if (node->data.call.resolved_class_name) {
            KRT_FREE(node->data.call.resolved_class_name);
        }
        if (node->data.call.resolved_mangled_name) {
            KRT_FREE(node->data.call.resolved_mangled_name);
        }
        return true;
    case AST_STATIC_METHOD_CALL:
        if (node->data.static_call.class_name) {
            KRT_FREE(node->data.static_call.class_name);
        }
        if (node->data.static_call.method_name) {
            KRT_FREE(node->data.static_call.method_name);
        }
        free_ast_node_array(node->data.static_call.arguments, node->data.static_call.argument_count);
        if (node->data.static_call.resolved_mangled_name) {
            KRT_FREE(node->data.static_call.resolved_mangled_name);
        }
        return true;
    case AST_MEMBER_ACCESS:
        ast_destroy_node(node->data.member_access.object);
        if (node->data.member_access.member_name) {
            KRT_FREE(node->data.member_access.member_name);
        }
        if (node->data.member_access.resolved_class_name) {
            KRT_FREE(node->data.member_access.resolved_class_name);
        }
        if (node->data.member_access.resolved_mangled_name) {
            KRT_FREE(node->data.member_access.resolved_mangled_name);
        }
        return true;
    case AST_ARRAY_ACCESS:
        ast_destroy_node(node->data.array_access.array);
        ast_destroy_node(node->data.array_access.index);
        return true;
    case AST_ARRAY_LITERAL:
        free_ast_node_array(node->data.array_literal.elements, node->data.array_literal.element_count);
        return true;
    case AST_NEW_EXPRESSION:
        if (node->data.new_expr.class_name) {
            KRT_FREE(node->data.new_expr.class_name);
        }
        free_ast_node_array(node->data.new_expr.arguments, node->data.new_expr.argument_count);
        free_string_array(node->data.new_expr.argument_names, node->data.new_expr.argument_count);
        return true;
    case AST_NEW_ARRAY_EXPRESSION:
        if (node->data.new_array_expr.element_type) {
            KRT_FREE(node->data.new_array_expr.element_type);
        }
        ast_destroy_node(node->data.new_array_expr.size);
        return true;
    case AST_DEFAULT_EXPRESSION:
        if (node->data.default_expr.type_name) {
            KRT_FREE(node->data.default_expr.type_name);
        }
        if (node->data.default_expr.type_expr) {
            ast_destroy_node(node->data.default_expr.type_expr);
        }
        return true;
    case AST_IS_EXPRESSION:
        if (node->data.is_expr.expression) {
            ast_destroy_node(node->data.is_expr.expression);
        }
        if (node->data.is_expr.type_name) {
            KRT_FREE(node->data.is_expr.type_name);
        }
        if (node->data.is_expr.type_expr) {
            ast_destroy_node(node->data.is_expr.type_expr);
        }
        if (node->data.is_expr.binding_name) {
            KRT_FREE(node->data.is_expr.binding_name);
        }
        return true;
    case AST_AS_EXPRESSION:
        if (node->data.as_expr.expression) {
            ast_destroy_node(node->data.as_expr.expression);
        }
        if (node->data.as_expr.type_name) {
            KRT_FREE(node->data.as_expr.type_name);
        }
        if (node->data.as_expr.type_expr) {
            ast_destroy_node(node->data.as_expr.type_expr);
        }
        return true;
    case AST_SIZEOF_EXPRESSION:
        if (node->data.sizeof_expr.type_name) {
            KRT_FREE(node->data.sizeof_expr.type_name);
        }
        return true;
    case AST_STACKALLOC_EXPRESSION:
        if (node->data.stackalloc_expr.type_name) {
            KRT_FREE(node->data.stackalloc_expr.type_name);
        }
        ast_destroy_node(node->data.stackalloc_expr.count_expr);
        return true;
    case AST_INTERPOLATED_STRING:
        free_string_array(node->data.interpolated_string.string_parts, node->data.interpolated_string.part_count);
        free_ast_node_array(node->data.interpolated_string.expressions,
                            node->data.interpolated_string.expression_count);
        return true;
    case AST_TUPLE_EXPRESSION:
        free_ast_node_array(node->data.tuple_expr.elements, node->data.tuple_expr.element_count);
        return true;
    case AST_TUPLE_ELEMENT_ACCESS:
        ast_destroy_node(node->data.tuple_element_access.tuple);
        return true;
    case AST_MATCH_EXPRESSION:
        ast_destroy_node(node->data.match_expr.expression);
        free_ast_node_array(node->data.match_expr.cases, node->data.match_expr.case_count);
        return true;
    case AST_PATTERN_CASE:
        ast_destroy_node(node->data.pattern_case.pattern);
        ast_destroy_node(node->data.pattern_case.when_clause);
        ast_destroy_node(node->data.pattern_case.body);
        return true;
    case AST_PATTERN_LITERAL:
        ast_destroy_node(node->data.pattern_literal.value);
        return true;
    case AST_PATTERN_VARIABLE:
        if (node->data.pattern_variable.name) {
            KRT_FREE(node->data.pattern_variable.name);
        }
        return true;
    case AST_PATTERN_TUPLE:
        free_ast_node_array(node->data.pattern_tuple.elements, node->data.pattern_tuple.element_count);
        return true;
    case AST_POINTER_DEREFERENCE:
        ast_destroy_node(node->data.pointer_deref.pointer);
        return true;
    case AST_ADDRESS_OF:
        ast_destroy_node(node->data.address_of.operand);
        return true;
    case AST_AWAIT_EXPRESSION:
        ast_destroy_node(node->data.await_expr.expression);
        return true;
    case AST_NULL_COALESCING:
        ast_destroy_node(node->data.null_coalescing.left);
        ast_destroy_node(node->data.null_coalescing.right);
        return true;
    case AST_NULL_CONDITIONAL:
        ast_destroy_node(node->data.null_conditional.expression);
        if (node->data.null_conditional.member_name) {
            KRT_FREE(node->data.null_conditional.member_name);
        }
        ast_destroy_node(node->data.null_conditional.arguments);
        return true;
    case AST_CAST_EXPRESSION:
        ast_destroy_node(node->data.cast_expr.expression);
        return true;
    case AST_LINQ_QUERY:
        if (node->data.linq_query.from_clause) {
            ast_destroy_node(node->data.linq_query.from_clause);
        }
        free_ast_node_array(node->data.linq_query.clauses, node->data.linq_query.clause_count);
        if (node->data.linq_query.select_clause) {
            ast_destroy_node(node->data.linq_query.select_clause);
        }
        return true;
    case AST_LINQ_FROM:
        if (node->data.linq_from.var_name) {
            KRT_FREE(node->data.linq_from.var_name);
        }
        if (node->data.linq_from.source) {
            ast_destroy_node(node->data.linq_from.source);
        }
        if (node->data.linq_from.type) {
            ast_destroy_node(node->data.linq_from.type);
        }
        return true;
    case AST_LINQ_WHERE:
        if (node->data.linq_where.condition) {
            ast_destroy_node(node->data.linq_where.condition);
        }
        return true;
    case AST_LINQ_SELECT:
        if (node->data.linq_select.expression) {
            ast_destroy_node(node->data.linq_select.expression);
        }
        if (node->data.linq_select.key_selector) {
            ast_destroy_node(node->data.linq_select.key_selector);
        }
        return true;
    case AST_LINQ_ORDERBY:
        if (node->data.linq_orderby.expression) {
            ast_destroy_node(node->data.linq_orderby.expression);
        }
        return true;
    case AST_LINQ_JOIN:
        if (node->data.linq_join.var_name) {
            KRT_FREE(node->data.linq_join.var_name);
        }
        if (node->data.linq_join.source) {
            ast_destroy_node(node->data.linq_join.source);
        }
        if (node->data.linq_join.join_var_name) {
            KRT_FREE(node->data.linq_join.join_var_name);
        }
        if (node->data.linq_join.join_source) {
            ast_destroy_node(node->data.linq_join.join_source);
        }
        if (node->data.linq_join.left_key) {
            ast_destroy_node(node->data.linq_join.left_key);
        }
        if (node->data.linq_join.right_key) {
            ast_destroy_node(node->data.linq_join.right_key);
        }
        if (node->data.linq_join.into_var_name) {
            KRT_FREE(node->data.linq_join.into_var_name);
        }
        return true;
    case AST_LINQ_LET:
        if (node->data.linq_let.var_name) {
            KRT_FREE(node->data.linq_let.var_name);
        }
        ast_destroy_node(node->data.linq_let.expression);
        return true;
    case AST_LINQ_GROUP:
        ast_destroy_node(node->data.linq_group.key_expression);
        ast_destroy_node(node->data.linq_group.element_expression);
        if (node->data.linq_group.into_var_name) {
            KRT_FREE(node->data.linq_group.into_var_name);
        }
        return true;
    default:
        return false;
    }
}

void ast_destroy_node(ASTNode* node) {
    if (!node || node->is_arena_allocated) {
        return;
    }

    if (!destroy_declaration_node(node) && !destroy_statement_node(node)) {
        destroy_expression_node(node);
    }

    KRT_FREE(node);
}

#include "AstVisit.inc"
