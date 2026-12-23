"""Regression tests for Wave 4 Re.KrtC frontend style, docs, memory and error-handling fixes."""
import os
from pathlib import Path
import re
import resource
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
COMPILER = Path(os.environ.get("KRTC", ROOT / "Re.KrtC/build/KrtC")).resolve()

LEXER_SOURCES = (
    "Re.KrtC/src/Compiler/Frontend/Lexer/Tokenizer.c",
    "Re.KrtC/src/Accelerator.c",
    "Re.KrtC/src/Core/Memory/Arena.c",
    "Re.KrtC/src/Core/Memory/Allocator.c",
)

PARSER_SOURCES = (
    "Re.KrtC/src/Compiler/Frontend/Lexer/Tokenizer.c",
    "Re.KrtC/src/Compiler/Frontend/Parser/Ast.c",
    "Re.KrtC/src/Compiler/Frontend/Parser/Parser.c",
    "Re.KrtC/src/Compiler/Frontend/Parser/ParserBase.c",
    "Re.KrtC/src/Compiler/Frontend/Parser/ParserAdvanced.c",
    "Re.KrtC/src/Compiler/Frontend/Parser/ParserExpression.c",
    "Re.KrtC/src/Compiler/Frontend/Parser/ParserStatement.c",
    "Re.KrtC/src/Compiler/Frontend/CompilerError.c",
    "Re.KrtC/src/Accelerator.c",
    "Re.KrtC/src/Core/Memory/Arena.c",
    "Re.KrtC/src/Core/Memory/Allocator.c",
)

AST_SOURCES = (
    "Re.KrtC/src/Compiler/Frontend/Parser/Ast.c",
    "Re.KrtC/src/Accelerator.c",
    "Re.KrtC/src/Core/Memory/Arena.c",
    "Re.KrtC/src/Core/Memory/Allocator.c",
)

LEXER_HARNESS = r'''
#include "Compiler/Frontend/Lexer/Tokenizer.h"
#include <stdio.h>
#include <string.h>

static int failures;

#define CHECK(cond, ...)                                                                                               \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            fprintf(stderr, __VA_ARGS__);                                                                              \
            fprintf(stderr, "\n");                                                                                     \
            failures++;                                                                                                \
        }                                                                                                              \
    } while (0)

static void check_save_restore_state(void) {
    Lexer* lexer = lexer_create("alpha beta gamma");
    CHECK(lexer != NULL, "lexer create failed");
    if (!lexer) {
        return;
    }
    KrtLexerState saved;
    KrtLexerSaveState(lexer, &saved);
    Token first = lexer_next_token(lexer);
    CHECK(first.type == TOKEN_IDENTIFIER && strcmp(first.value, "alpha") == 0, "first token type=%d", (int)first.type);
    Token second = lexer_next_token(lexer);
    CHECK(second.type == TOKEN_IDENTIFIER && strcmp(second.value, "beta") == 0, "second token type=%d",
          (int)second.type);
    CHECK(lexer->position > saved.position, "position did not advance");
    KrtLexerRestoreState(lexer, &saved);
    CHECK(lexer->position == saved.position && lexer->line == saved.line && lexer->column == saved.column,
          "state not restored pos=%d line=%d col=%d", lexer->position, lexer->line, lexer->column);
    first = lexer_next_token(lexer);
    CHECK(first.type == TOKEN_IDENTIFIER && strcmp(first.value, "alpha") == 0, "replayed token type=%d",
          (int)first.type);
    lexer_destroy(lexer);

    lexer = lexer_create("\"unterminated");
    CHECK(lexer != NULL, "lexer create failed");
    if (!lexer) {
        return;
    }
    KrtLexerSaveState(lexer, &saved);
    Token bad = lexer_next_token(lexer);
    CHECK(bad.type == TOKEN_EOF && lexer->error_count == 1, "bad token type=%d errors=%d", (int)bad.type,
          lexer->error_count);
    KrtLexerRestoreState(lexer, &saved);
    CHECK(lexer->error_count == 0 && lexer->error_line == 0 && lexer->error_message[0] == '\0',
          "error state not restored count=%d line=%d", lexer->error_count, lexer->error_line);
    CHECK(lexer->position == 0 && lexer->line == 1 && lexer->column == 1, "position not restored");
    KrtLexerSaveState(NULL, &saved);
    KrtLexerRestoreState(NULL, &saved);
    KrtLexerSaveState(lexer, NULL);
    KrtLexerRestoreState(lexer, NULL);
    lexer_destroy(lexer);
}

int main(void) {
    check_save_restore_state();
    return failures ? 1 : 0;
}
'''

PARSER_HARNESS = r'''
#include "Compiler/Frontend/Parser/ParserBase.h"
#include "Compiler/Frontend/Parser/ParserExpression.h"
#include "Compiler/Frontend/Parser/ParserStatement.h"
#include "Compiler/Frontend/CompilerError.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures;

#define CHECK(cond, ...)                                                                                               \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            fprintf(stderr, __VA_ARGS__);                                                                              \
            fprintf(stderr, "\n");                                                                                     \
            failures++;                                                                                                \
        }                                                                                                              \
    } while (0)

static ASTNode* find_node(ASTNode* node, ASTNodeType type) {
    if (!node) {
        return NULL;
    }
    if (node->type == type) {
        return node;
    }
    switch (node->type) {
    case AST_PROGRAM:
    case AST_BLOCK:
        for (int i = 0; i < node->data.block.statement_count; i++) {
            ASTNode* hit = find_node(node->data.block.statements[i], type);
            if (hit) {
                return hit;
            }
        }
        break;
    case AST_FUNCTION_DECLARATION:
    case AST_ASYNC_FUNCTION:
        return find_node(node->data.function_decl.body, type);
    case AST_VARIABLE_DECLARATION:
    case AST_STATIC_VARIABLE_DECLARATION:
        return find_node(node->data.variable_decl.value, type);
    case AST_IF_STATEMENT:
        return find_node(node->data.if_stmt.then_branch, type);
    case AST_WHILE_STATEMENT:
        return find_node(node->data.while_stmt.body, type);
    case AST_FOR_STATEMENT:
        return find_node(node->data.for_stmt.body, type);
    case AST_FOREACH_STATEMENT:
        return find_node(node->data.foreach_stmt.body, type);
    case AST_RETURN_STATEMENT:
        return find_node(node->data.return_stmt.value, type);
    default:
        break;
    }
    return NULL;
}

static ASTNode* parse_source(const char* source, Parser** out_parser, Lexer** out_lexer) {
    Lexer* lexer = lexer_create(source);
    Parser* parser = lexer ? parser_create(lexer) : NULL;
    ASTNode* program = parser ? parser_parse(parser) : NULL;
    *out_parser = parser;
    *out_lexer = lexer;
    return program;
}

static void destroy_parse(Parser* parser, Lexer* lexer) {
    if (parser) {
        parser_destroy(parser);
    }
    if (lexer) {
        lexer_destroy(lexer);
    }
}

static size_t capture_stderr(void (*callback)(void*), void* context, char* buffer, size_t capacity) {
    fflush(stderr);
    int saved = dup(STDERR_FILENO);
    FILE* temporary = tmpfile();
    if (saved < 0 || !temporary) {
        return 0;
    }
    dup2(fileno(temporary), STDERR_FILENO);
    callback(context);
    fflush(stderr);
    dup2(saved, STDERR_FILENO);
    close(saved);
    rewind(temporary);
    size_t length = fread(buffer, 1, capacity - 1, temporary);
    buffer[length] = '\0';
    fclose(temporary);
    return length;
}

typedef struct {
    const char* source;
    char* output;
    size_t capacity;
    Parser* parser;
    Lexer* lexer;
    ASTNode* program;
} ParseCapture;

static void run_parse_capture(void* context) {
    ParseCapture* capture = context;
    capture->program = parse_source(capture->source, &capture->parser, &capture->lexer);
}

static void check_parser_add_declared_function(void) {
    Lexer* lexer = lexer_create("int32 main() { return 0; }");
    Parser* parser = lexer ? parser_create(lexer) : NULL;
    CHECK(parser != NULL, "parser create failed");
    if (!parser) {
        return;
    }
    char name[32];
    for (int i = 0; i < 40; i++) {
        snprintf(name, sizeof(name), "func_%d", i);
        parser_add_declared_function(parser, name);
    }
    parser_add_declared_function(parser, "func_0");
    parser_add_declared_function(parser, "func_39");
    parser_add_declared_function(parser, NULL);
    CHECK(parser->declared_function_count == 40, "declared count=%d", parser->declared_function_count);
    CHECK(parser->declared_function_capacity >= 40, "declared capacity=%d", parser->declared_function_capacity);
    for (int i = 0; i < parser->declared_function_count; i++) {
        CHECK(parser->declared_functions[i] != NULL, "declared function %d is NULL", i);
    }
    CHECK(strcmp(parser->declared_functions[0], "func_0") == 0, "first name=%s", parser->declared_functions[0]);
    CHECK(strcmp(parser->declared_functions[39], "func_39") == 0, "last name=%s", parser->declared_functions[39]);
    destroy_parse(parser, lexer);
}

static void check_lookahead_sequences(void) {
    char source[8192];
    size_t length = (size_t)snprintf(source, sizeof(source), "Box<");
    for (int i = 0; i < 120; i++) {
        length += (size_t)snprintf(source + length, sizeof(source) - length, "%sT%d", i ? "," : "", i);
    }
    snprintf(source + length, sizeof(source) - length, "> value;");
    Parser* parser = NULL;
    Lexer* lexer = NULL;
    ASTNode* program = parse_source(source, &parser, &lexer);
    CHECK(program != NULL && parser && parser->error_count == 0, "long generic errors=%d",
          parser ? parser->error_count : -1);
    ASTNode* decl = find_node(program, AST_VARIABLE_DECLARATION);
    CHECK(decl && decl->data.variable_decl.template_instantiation_type &&
              strncmp(decl->data.variable_decl.template_instantiation_type, "Box<T0,T1", 9) == 0,
          "long generic type name missing");
    destroy_parse(parser, lexer);

    program = parse_source("int32 ******************** pointer;", &parser, &lexer);
    CHECK(program != NULL && parser && parser->error_count == 0, "pointer decl errors=%d",
          parser ? parser->error_count : -1);
    decl = find_node(program, AST_VARIABLE_DECLARATION);
    CHECK(decl && decl->data.variable_decl.pointer_depth == 20, "pointer depth=%d",
          decl ? decl->data.variable_decl.pointer_depth : -1);
    destroy_parse(parser, lexer);

    program = parse_source("int32[][][] matrix;", &parser, &lexer);
    CHECK(program != NULL && parser && parser->error_count == 0, "array type errors=%d",
          parser ? parser->error_count : -1);
    decl = find_node(program, AST_VARIABLE_DECLARATION);
    CHECK(decl && decl->data.variable_decl.is_array, "array type not marked array");
    destroy_parse(parser, lexer);

    program = parse_source("int32 f(byte* b) { fixed(Box<int32>* p = b) { } return 0; }", &parser, &lexer);
    CHECK(program != NULL && parser && parser->error_count == 0, "fixed generic errors=%d",
          parser ? parser->error_count : -1);
    ASTNode* fixed = find_node(program, AST_FIXED_STATEMENT);
    CHECK(fixed && fixed->data.fixed_statement.variable_name &&
              strcmp(fixed->data.fixed_statement.variable_name, "p") == 0,
          "fixed variable name missing");
    destroy_parse(parser, lexer);

    program = parse_source("int32 f(int32 x) { fixed(x) { } return 0; }", &parser, &lexer);
    CHECK(program != NULL && parser && parser->error_count == 0, "fixed expression errors=%d",
          parser ? parser->error_count : -1);
    fixed = find_node(program, AST_FIXED_STATEMENT);
    CHECK(fixed && fixed->data.fixed_statement.variable_name == NULL, "fixed expression set variable name");
    destroy_parse(parser, lexer);
}

static void check_silent_null_diagnostics(void) {
    const char* cases[][2] = {
        {"int32 f { return 0; }", "expected ';' after declaration"},
        {"int32 f(int32) { return 0; }", "expected parameter name"},
        {"int32 f(int32 x", "expected ')' after function parameters"},
        {"int32 f() return 0;", "expected '{' or ';' after function declaration"},
        {"int32 f() { var = 1; return 0; }", "expected type in variable declaration"},
        {"int32 f() { int32[] = 1; return 0; }", "expected variable name"},
        {"int32 f() { int32 x[2; return 0; }", "expected ']' after array size"},
        {"int32 f() { int32 x = 1 return 0; }", "expected ';' after declaration"},
        {"int32 f() { var x = ; return 0; }", "expected an expression"},
        {"int32 f() { print 1; return 0; }", "expected '(' after 'print'"},
        {"int32 f() { if 1 { } return 0; }", "expected '(' after 'if'"},
        {"int32 f() { if (1 { } return 0; }", "expected ')' after if condition"},
        {"int32 f() { while 1 { } return 0; }", "expected '(' after 'while'"},
        {"int32 f() { while (1 { } return 0; }", "expected ')' after while condition"},
        {"int32 f() { for 1 { } return 0; }", "expected '(' after 'for'"},
        {"int32 f() { for (int32 i = 0; i < 3 i++) { } return 0; }", "expected ';' after for condition"},
        {"int32 f() { for (int32 i = 0; i < 3; i++ { } return 0; }", "expected ')' after for clauses"},
        {"int32 f() { foreach 1 { } return 0; }", "expected '(' after 'foreach'"},
        {"int32 f() { foreach (int32 in xs) { } return 0; }", "expected foreach variable name"},
        {"int32 f() { foreach (int32 x xs) { } return 0; }", "expected 'in' after foreach variable"},
        {"int32 f() { foreach (int32 x in xs { } return 0; }", "expected ')' after foreach iterable"},
        {"int32 f() { break 1; return 0; }", "expected ';' after 'break'"},
        {"int32 f() { continue 1; return 0; }", "expected ';' after 'continue'"},
        {"int32 f() { x + 1 }", "expected ';' after expression"},
        {"int32 f() { { int32 x = 1; }", "expected '}' to close block"},
        {"int32 f() { var g = function x => x; return 0; }", "expected '(' after 'function'"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        char output[8192];
        ParseCapture capture = {cases[i][0], output, sizeof(output), NULL, NULL, NULL};
        capture_stderr(run_parse_capture, &capture, output, sizeof(output));
        CHECK(capture.parser && capture.parser->error_count > 0, "source=%s errors=%d", cases[i][0],
              capture.parser ? capture.parser->error_count : -1);
        CHECK(strstr(output, cases[i][1]) != NULL, "source=%s missing '%s' in: %s", cases[i][0], cases[i][1], output);
        destroy_parse(capture.parser, capture.lexer);
    }

    const char* valid[] = {
        "int32 f(int32 x) { int32 y = x + 1; if (y > 0) { return y; } while (y > 0) { y = y - 1; } return 0; }",
        "int32 f() { for (int32 i = 0; i < 3; i++) { } foreach (int32 v in xs) { } return 0; }",
        "int32 f() { print(1, 2); break; continue; return 0; }",
        "int32 f(int32 x) { switch (x) { case 1: return 1; default: return 2; } }",
        "int32 f() { try { return 1; } catch (Exception e) { return 2; } finally { } }",
        "class Foo { public int32 x; public Foo() { x = 5; } }",
    };
    for (size_t i = 0; i < sizeof(valid) / sizeof(valid[0]); i++) {
        Parser* parser = NULL;
        Lexer* lexer = NULL;
        ASTNode* program = parse_source(valid[i], &parser, &lexer);
        CHECK(program != NULL && parser && parser->error_count == 0, "valid source=%s errors=%d", valid[i],
              parser ? parser->error_count : -1);
        destroy_parse(parser, lexer);
    }
}

int main(void) {
    check_parser_add_declared_function();
    check_lookahead_sequences();
    check_silent_null_diagnostics();
    return failures ? 1 : 0;
}
'''

AST_HARNESS = r'''
#include "Compiler/Frontend/Parser/Ast.h"
#include "Core/Memory/Allocator.h"
#include "Core/Utils/KrtCommon.h"
#include <stdio.h>
#include <string.h>

static int failures;

#define CHECK(cond, ...)                                                                                               \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            fprintf(stderr, __VA_ARGS__);                                                                              \
            fprintf(stderr, "\n");                                                                                     \
            failures++;                                                                                                \
        }                                                                                                              \
    } while (0)

static ASTNode* node(ASTNodeType type) {
    ASTNode* result = ast_create_node(type, 1, 1);
    CHECK(result != NULL, "create node %d failed", (int)type);
    return result;
}

static ASTNode* number(void) {
    return node(AST_NUMBER);
}

static char* heap_str(const char* text) {
    return KRT_STRDUP(text);
}

static ASTNode** node_array(int count) {
    ASTNode** items = (ASTNode**)KRT_MALLOC(sizeof(ASTNode*) * (size_t)count);
    for (int i = 0; i < count; i++) {
        items[i] = number();
    }
    return items;
}

static char** string_array(int count) {
    char** items = (char**)KRT_MALLOC(sizeof(char*) * (size_t)count);
    for (int i = 0; i < count; i++) {
        items[i] = heap_str("item");
    }
    return items;
}

static void check_all_enum_values_destroy(void) {
    size_t baseline = KrtMemoryGetBlockCount();
    for (int type = 0; type <= (int)AST_POINTER_ASSIGNMENT; type++) {
        ASTNode* item = ast_create_node((ASTNodeType)type, 1, 1);
        CHECK(item != NULL, "create type %d failed", type);
        ast_destroy_node(item);
    }
    CHECK(KrtMemoryGetBlockCount() == baseline, "leaf destroy leaked blocks=%zu baseline=%zu",
          KrtMemoryGetBlockCount(), baseline);
}

static void check_missing_cases_destroy(void) {
    size_t baseline = KrtMemoryGetBlockCount();

    ASTNode* program = node(AST_PROGRAM);
    program->data.block.statements = node_array(1);
    program->data.block.statement_count = 1;
    ast_destroy_node(program);

    ASTNode* ternary = node(AST_TERNARY_OPERATION);
    ternary->data.ternary_op.condition = number();
    ternary->data.ternary_op.true_value = number();
    ternary->data.ternary_op.false_value = number();
    ast_destroy_node(ternary);

    ASTNode* new_expr = node(AST_NEW_EXPRESSION);
    new_expr->data.new_expr.class_name = heap_str("Foo");
    new_expr->data.new_expr.arguments = node_array(1);
    new_expr->data.new_expr.argument_count = 1;
    new_expr->data.new_expr.argument_names = string_array(1);
    ast_destroy_node(new_expr);

    ASTNode* new_array = node(AST_NEW_ARRAY_EXPRESSION);
    new_array->data.new_array_expr.element_type = heap_str("int32");
    new_array->data.new_array_expr.size = number();
    ast_destroy_node(new_array);

    ASTNode* ns = node(AST_NAMESPACE_DECLARATION);
    ns->data.namespace_decl.name = heap_str("Demo");
    ns->data.namespace_decl.body = node(AST_BLOCK);
    ast_destroy_node(ns);

    ASTNode* default_clause = node(AST_DEFAULT_CLAUSE);
    default_clause->data.default_clause.statements = node_array(1);
    default_clause->data.default_clause.statement_count = 1;
    ast_destroy_node(default_clause);

    ASTNode* brk = node(AST_BREAK_STATEMENT);
    brk->data.break_stmt.value = number();
    brk->data.break_stmt.resolved_class_name = heap_str("Foo");
    ast_destroy_node(brk);

    ASTNode* cont = node(AST_CONTINUE_STATEMENT);
    cont->data.continue_stmt.value = number();
    ast_destroy_node(cont);

    ASTNode* del = node(AST_DELETE_STATEMENT);
    del->data.delete_stmt.value = number();
    del->data.delete_stmt.resolved_class_name = heap_str("Foo");
    ast_destroy_node(del);

    ASTNode* linq_let = node(AST_LINQ_LET);
    linq_let->data.linq_let.var_name = heap_str("x");
    linq_let->data.linq_let.expression = number();
    ast_destroy_node(linq_let);

    ASTNode* linq_group = node(AST_LINQ_GROUP);
    linq_group->data.linq_group.key_expression = number();
    linq_group->data.linq_group.element_expression = number();
    linq_group->data.linq_group.into_var_name = heap_str("g");
    ast_destroy_node(linq_group);

    ASTNode* sizeof_expr = node(AST_SIZEOF_EXPRESSION);
    sizeof_expr->data.sizeof_expr.type_name = heap_str("int32");
    ast_destroy_node(sizeof_expr);

    ASTNode* stackalloc_expr = node(AST_STACKALLOC_EXPRESSION);
    stackalloc_expr->data.stackalloc_expr.type_name = heap_str("int32");
    stackalloc_expr->data.stackalloc_expr.count_expr = number();
    ast_destroy_node(stackalloc_expr);

    ASTNode* interpolated = node(AST_INTERPOLATED_STRING);
    interpolated->data.interpolated_string.string_parts = string_array(2);
    interpolated->data.interpolated_string.part_count = 2;
    interpolated->data.interpolated_string.expressions = node_array(1);
    interpolated->data.interpolated_string.expression_count = 1;
    ast_destroy_node(interpolated);

    ASTNode* tuple_type = node(AST_TUPLE_TYPE);
    tuple_type->data.tuple_type.element_types = (KrtSourceType*)KRT_MALLOC(sizeof(KrtSourceType));
    memset(tuple_type->data.tuple_type.element_types, 0, sizeof(KrtSourceType));
    tuple_type->data.tuple_type.element_types[0].type_name = heap_str("int32");
    tuple_type->data.tuple_type.element_count = 1;
    ast_destroy_node(tuple_type);

    ASTNode* tuple_expr = node(AST_TUPLE_EXPRESSION);
    tuple_expr->data.tuple_expr.elements = node_array(1);
    tuple_expr->data.tuple_expr.element_count = 1;
    ast_destroy_node(tuple_expr);

    ASTNode* tuple_access = node(AST_TUPLE_ELEMENT_ACCESS);
    tuple_access->data.tuple_element_access.tuple = number();
    ast_destroy_node(tuple_access);

    ASTNode* match = node(AST_MATCH_EXPRESSION);
    match->data.match_expr.expression = number();
    match->data.match_expr.cases = node_array(1);
    match->data.match_expr.case_count = 1;
    ast_destroy_node(match);

    ASTNode* pattern_case = node(AST_PATTERN_CASE);
    pattern_case->data.pattern_case.pattern = number();
    pattern_case->data.pattern_case.when_clause = number();
    pattern_case->data.pattern_case.body = number();
    ast_destroy_node(pattern_case);

    ASTNode* pattern_literal = node(AST_PATTERN_LITERAL);
    pattern_literal->data.pattern_literal.value = number();
    ast_destroy_node(pattern_literal);

    ASTNode* pattern_variable = node(AST_PATTERN_VARIABLE);
    pattern_variable->data.pattern_variable.name = heap_str("x");
    ast_destroy_node(pattern_variable);

    ASTNode* pattern_tuple = node(AST_PATTERN_TUPLE);
    pattern_tuple->data.pattern_tuple.elements = node_array(1);
    pattern_tuple->data.pattern_tuple.element_count = 1;
    ast_destroy_node(pattern_tuple);

    ASTNode* deref = node(AST_POINTER_DEREFERENCE);
    deref->data.pointer_deref.pointer = number();
    ast_destroy_node(deref);

    ASTNode* address_of = node(AST_ADDRESS_OF);
    address_of->data.address_of.operand = number();
    ast_destroy_node(address_of);

    ASTNode* fixed = node(AST_FIXED_STATEMENT);
    fixed->data.fixed_statement.variable_name = heap_str("p");
    fixed->data.fixed_statement.expression = number();
    fixed->data.fixed_statement.body = node(AST_BLOCK);
    ast_destroy_node(fixed);

    ASTNode* async_fn = node(AST_ASYNC_FUNCTION);
    async_fn->data.function_decl.name = heap_str("f");
    async_fn->data.function_decl.parameters = string_array(1);
    async_fn->data.function_decl.parameter_count = 1;
    async_fn->data.function_decl.parameter_types = (KrtTokenType*)KRT_MALLOC(sizeof(KrtTokenType));
    async_fn->data.function_decl.parameter_is_params = (int*)KRT_MALLOC(sizeof(int));
    async_fn->data.function_decl.parameter_is_nullable = (int*)KRT_MALLOC(sizeof(int));
    async_fn->data.function_decl.parameter_is_array = (int*)KRT_MALLOC(sizeof(int));
    async_fn->data.function_decl.parameter_default_values = node_array(1);
    async_fn->data.function_decl.body = node(AST_BLOCK);
    ast_destroy_node(async_fn);

    ASTNode* await_expr = node(AST_AWAIT_EXPRESSION);
    await_expr->data.await_expr.expression = number();
    ast_destroy_node(await_expr);

    ASTNode* delegate_type = node(AST_DELEGATE_TYPE);
    delegate_type->data.delegate_decl.name = heap_str("D");
    delegate_type->data.delegate_decl.parameters = string_array(1);
    delegate_type->data.delegate_decl.parameter_types = (KrtTokenType*)KRT_MALLOC(sizeof(KrtTokenType));
    delegate_type->data.delegate_decl.parameter_count = 1;
    ast_destroy_node(delegate_type);

    ASTNode* nullable = node(AST_NULLABLE_TYPE);
    nullable->data.nullable_type.type_expr = number();
    ast_destroy_node(nullable);

    ASTNode* coalescing = node(AST_NULL_COALESCING);
    coalescing->data.null_coalescing.left = number();
    coalescing->data.null_coalescing.right = number();
    ast_destroy_node(coalescing);

    ASTNode* conditional = node(AST_NULL_CONDITIONAL);
    conditional->data.null_conditional.expression = number();
    conditional->data.null_conditional.member_name = heap_str("field");
    conditional->data.null_conditional.arguments = number();
    ast_destroy_node(conditional);

    ASTNode* cast = node(AST_CAST_EXPRESSION);
    cast->data.cast_expr.expression = number();
    ast_destroy_node(cast);

    ASTNode* pointer_assignment = node(AST_POINTER_ASSIGNMENT);
    pointer_assignment->data.pointer_assignment.pointer = number();
    pointer_assignment->data.pointer_assignment.value = number();
    ast_destroy_node(pointer_assignment);

    CHECK(KrtMemoryGetBlockCount() == baseline, "missing case destroy leaked blocks=%zu baseline=%zu",
          KrtMemoryGetBlockCount(), baseline);
}

static void check_fixed_fields_destroy(void) {
    size_t baseline = KrtMemoryGetBlockCount();

    ASTNode* function = node(AST_FUNCTION_DECLARATION);
    function->data.function_decl.name = heap_str("f");
    function->data.function_decl.parameters = string_array(1);
    function->data.function_decl.parameter_count = 1;
    function->data.function_decl.parameter_types = (KrtTokenType*)KRT_MALLOC(sizeof(KrtTokenType));
    function->data.function_decl.parameter_is_params = (int*)KRT_MALLOC(sizeof(int));
    function->data.function_decl.parameter_is_nullable = (int*)KRT_MALLOC(sizeof(int));
    function->data.function_decl.parameter_is_array = (int*)KRT_MALLOC(sizeof(int));
    function->data.function_decl.parameter_default_values = node_array(1);
    function->data.function_decl.body = node(AST_BLOCK);
    ast_destroy_node(function);

    ASTNode* static_function = node(AST_STATIC_FUNCTION_DECLARATION);
    static_function->data.static_function_decl.name = heap_str("f");
    static_function->data.static_function_decl.parameters = string_array(1);
    static_function->data.static_function_decl.parameter_count = 1;
    static_function->data.static_function_decl.parameter_types = (KrtTokenType*)KRT_MALLOC(sizeof(KrtTokenType));
    static_function->data.static_function_decl.parameter_is_params = (int*)KRT_MALLOC(sizeof(int));
    static_function->data.static_function_decl.parameter_is_nullable = (int*)KRT_MALLOC(sizeof(int));
    static_function->data.static_function_decl.parameter_is_array = (int*)KRT_MALLOC(sizeof(int));
    static_function->data.static_function_decl.parameter_default_values = node_array(1);
    static_function->data.static_function_decl.body = node(AST_BLOCK);
    ast_destroy_node(static_function);

    ASTNode* constructor = node(AST_CONSTRUCTOR_DECLARATION);
    constructor->data.constructor_decl.parameters = string_array(1);
    constructor->data.constructor_decl.parameter_count = 1;
    constructor->data.constructor_decl.parameter_types = (KrtTokenType*)KRT_MALLOC(sizeof(KrtTokenType));
    constructor->data.constructor_decl.body = node(AST_BLOCK);
    constructor->data.constructor_decl.base_arguments = node_array(1);
    constructor->data.constructor_decl.base_argument_count = 1;
    ast_destroy_node(constructor);

    ASTNode* property = node(AST_PROPERTY_DECLARATION);
    property->data.property_decl.name = heap_str("Value");
    property->data.property_decl.getter = node(AST_PROPERTY_GETTER);
    property->data.property_decl.setter = node(AST_PROPERTY_SETTER);
    property->data.property_decl.initial_value = number();
    property->data.property_decl.attributes = node_array(1);
    property->data.property_decl.attribute_count = 1;
    property->data.property_decl.backing_field_name = heap_str("_value");
    ast_destroy_node(property);

    ASTNode* lambda = node(AST_LAMBDA_EXPRESSION);
    lambda->data.lambda_expr.parameters = string_array(1);
    lambda->data.lambda_expr.parameter_count = 1;
    lambda->data.lambda_expr.parameter_types = (KrtSourceType*)KRT_MALLOC(sizeof(KrtSourceType));
    memset(lambda->data.lambda_expr.parameter_types, 0, sizeof(KrtSourceType));
    lambda->data.lambda_expr.parameter_types[0].type_name = heap_str("int32");
    lambda->data.lambda_expr.captures = string_array(1);
    lambda->data.lambda_expr.capture_count = 1;
    lambda->data.lambda_expr.capture_types = (KrtSourceType*)KRT_MALLOC(sizeof(KrtSourceType));
    memset(lambda->data.lambda_expr.capture_types, 0, sizeof(KrtSourceType));
    lambda->data.lambda_expr.capture_types[0].type_name = heap_str("int64");
    lambda->data.lambda_expr.body = node(AST_BLOCK);
    lambda->data.lambda_expr.expression = number();
    ast_destroy_node(lambda);

    ASTNode* is_expr = node(AST_IS_EXPRESSION);
    is_expr->data.is_expr.expression = number();
    is_expr->data.is_expr.type_name = heap_str("Foo");
    is_expr->data.is_expr.type_expr = number();
    is_expr->data.is_expr.binding_name = heap_str("bound");
    ast_destroy_node(is_expr);

    CHECK(KrtMemoryGetBlockCount() == baseline, "fixed field destroy leaked blocks=%zu baseline=%zu",
          KrtMemoryGetBlockCount(), baseline);
}

int main(void) {
    check_all_enum_values_destroy();
    check_missing_cases_destroy();
    check_fixed_fields_destroy();
    return failures ? 1 : 0;
}
'''


def no_core():
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))


def function_length(source, name):
    lines = source.splitlines()
    pattern = re.compile(r"^(?:static\s+)?[A-Za-z_][A-Za-z0-9_ \*]*\b" + re.escape(name) + r"\s*\([^;]*\)\s*\{$")
    for index, line in enumerate(lines):
        if pattern.match(line):
            end = index + 1
            while end < len(lines) and lines[end] != "}":
                end += 1
            return end - index + 1
    return None


class FrontendW4Regressions(unittest.TestCase):
    def run_harness(self, source, sources):
        compiler = os.environ.get("CC", "cc")
        with tempfile.TemporaryDirectory(prefix="kairote-w4-harness-") as directory:
            harness = Path(directory) / "Harness.c"
            binary = Path(directory) / "Harness"
            harness.write_text(source)
            command = [compiler, "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                       "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                       "-I" + str(ROOT / "Re.KrtC/src"), "-I" + str(ROOT / "Re.KrtC/Shared"),
                       str(harness), *[str(ROOT / path) for path in sources],
                       "-lpthread", "-lm", "-o", str(binary)]
            try:
                build = subprocess.run(command, capture_output=True, text=True, timeout=120)
            except OSError as exc:
                self.skipTest(f"C compiler unavailable: {exc}")
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            environment = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:halt_on_error=1",
                               UBSAN_OPTIONS="halt_on_error=1")
            executed = subprocess.run([str(binary)], capture_output=True, text=True, timeout=60,
                                      env=environment)
            self.assertEqual(executed.returncode, 0, executed.stdout + executed.stderr)

    def test_lexer_w4_regressions(self):
        self.run_harness(LEXER_HARNESS, LEXER_SOURCES)

    def test_parser_w4_regressions(self):
        self.run_harness(PARSER_HARNESS, PARSER_SOURCES)

    def test_ast_destroy_w4_regressions(self):
        self.run_harness(AST_HARNESS, AST_SOURCES)

    def test_ast_destroy_covers_every_node_type(self):
        header = (ROOT / "Re.KrtC/src/Compiler/Frontend/Parser/Ast.h").read_text()
        match = re.search(r"typedef enum \{(.*?)\} ASTNodeType;", header, re.S)
        self.assertIsNotNone(match)
        enums = [line.strip().rstrip(",") for line in match.group(1).splitlines() if line.strip()]
        source = (ROOT / "Re.KrtC/src/Compiler/Frontend/Parser/Ast.c").read_text()
        cases = re.findall(r"case (AST_[A-Z0-9_]+):", source)
        self.assertEqual(len(enums), 106)
        self.assertEqual(sorted(set(enums)), sorted(set(cases)))
        self.assertEqual(len(cases), len(set(cases)))

    def test_compiler_error_header_documents_api(self):
        header = (ROOT / "Re.KrtC/src/Compiler/Frontend/CompilerError.h").read_text()
        for name in ("KrtErrorReportCreate", "KrtErrorReportDestroy", "KrtErrorReportSetSourceCode",
                     "KrtErrorReportSetFilePath", "KrtErrorReportAdd", "KrtErrorReportAddEx",
                     "KrtErrorReportPrint", "KrtErrorStageName", "KrtErrorSeverityName"):
            index = header.index(name + "(")
            self.assertIn("@brief", header[header.rindex("/**", 0, index):index])
        self.assertIn("errors and source_code are owned by the report", header)
        self.assertIn("owned by the report", header)

    def test_compiler_error_unused_color_macros_removed(self):
        source = (ROOT / "Re.KrtC/src/Compiler/Frontend/CompilerError.c").read_text()
        for macro in ("KRT_COL_GREEN", "KRT_COL_BLUE", "KRT_COL_BOLD", "KRT_COL_MAGENTA", "KRT_COL_WHITE"):
            self.assertNotIn(macro, source)

    def test_enum_parser_operator_spacing(self):
        source = (ROOT / "Re.KrtC/src/Compiler/Frontend/Parser/EnumParser.inc").read_text()
        self.assertNotIn("operator==", source)
        self.assertIn("op == TOKEN_MINUS", source)

    def test_parser_base_header_docs_and_cleanup(self):
        header = (ROOT / "Re.KrtC/src/Compiler/Frontend/Parser/ParserBase.h").read_text()
        for name in ("parser_add_declared_function", "parser_is_type_keyword", "parser_advance",
                     "KrtParserReserveNodeArray", "KrtParserReserveStringArray"):
            index = header.index(name + "(")
            self.assertIn("@brief", header[header.rindex("/**", 0, index):index])
        self.assertNotIn("parser_parse_parameter_list", header)
        self.assertNotIn("parser_free_parameter_list", header)
        source = (ROOT / "Re.KrtC/src/Compiler/Frontend/Parser/ParserBase.c").read_text()
        self.assertIn("if (!copy)", source)
        self.assertIn("INT_MAX / 2", source)
        self.assertNotIn("hist_", source)

    def test_parser_header_docs_and_cleanup(self):
        header = (ROOT / "Re.KrtC/src/Compiler/Frontend/Parser/Parser.h").read_text()
        self.assertNotIn("hist_type", header)
        self.assertNotIn("hist_line", header)
        self.assertNotIn("hist_len", header)
        for name in ("parser_report_error", "parser_create", "parser_create_with_arena", "parser_destroy",
                     "parser_parse", "KrtParserParseTryStatement", "KrtParserParseThrowStatement",
                     "parser_parse_switch_statement", "parser_parse_foreach_statement"):
            index = header.index(name + "(")
            self.assertIn("@brief", header[header.rindex("/**", 0, index):index])
        self.assertNotIn("parser_parse_try_statement", header)
        self.assertNotIn("parser_parse_throw_statement", header)
        source = (ROOT / "Re.KrtC/src/Compiler/Frontend/Parser/Parser.c").read_text()
        self.assertNotIn("extern ASTNode* parser_parse_statement", source)

    def test_expression_and_statement_header_docs(self):
        expression = (ROOT / "Re.KrtC/src/Compiler/Frontend/Parser/ParserExpression.h").read_text()
        for name in ("parser_parse_call", "parser_parse_primary", "get_operator_precedence",
                     "parser_parse_binary_operation", "parser_parse_postfix_expression",
                     "parser_parse_ternary_operation", "parser_parse_expression"):
            index = expression.index(name + "(")
            self.assertIn("@brief", expression[expression.rindex("/**", 0, index):index])
        statement = (ROOT / "Re.KrtC/src/Compiler/Frontend/Parser/ParserStatement.h").read_text()
        for name in ("parser_parse_print_statement", "parser_parse_return_statement", "parser_parse_if_statement",
                     "parser_parse_while_statement", "parser_parse_for_statement", "parser_parse_block",
                     "parser_parse_statement"):
            index = statement.index(name + "(")
            self.assertIn("@brief", statement[statement.rindex("/**", 0, index):index])

    def test_tokenizer_header_docs_and_cleanup(self):
        header = (ROOT / "Re.KrtC/src/Compiler/Frontend/Lexer/Tokenizer.h").read_text()
        self.assertNotIn("#ifdef _WIN32\n\n#endif", header)
        for name in ("lexer_create", "lexer_destroy", "lexer_reset", "lexer_next_token", "lexer_peek_token",
                     "lexer_peek_nth_token", "token_free", "token_type_to_string", "KrtLexerSaveState",
                     "KrtLexerRestoreState"):
            index = header.index(name + "(")
            self.assertIn("@brief", header[header.rindex("/**", 0, index):index])

    def test_ast_header_docs_and_style(self):
        header = (ROOT / "Re.KrtC/src/Compiler/Frontend/Parser/Ast.h").read_text()
        for name in ("ast_create_node", "ast_create_node_arena", "ast_destroy_node"):
            index = header.index(name + "(")
            self.assertIn("@brief", header[header.rindex("/**", 0, index):index])
        self.assertNotIn("struct {\n        } pattern_wildcard;", header)
        self.assertIn("char unused;", header)
        self.assertNotIn("int is_const; /*", header)
        self.assertNotIn("int declaration_kind; /*", header)
        self.assertIn("template_instantiation_type", header)

    def test_parser_statement_comments_and_lengths(self):
        statement = (ROOT / "Re.KrtC/src/Compiler/Frontend/Parser/ParserStatement.c").read_text()
        self.assertNotIn("后续解决", statement)
        self.assertNotIn("强制跳过", statement)
        expression = (ROOT / "Re.KrtC/src/Compiler/Frontend/Parser/ParserExpression.c").read_text()
        self.assertNotIn("/* the tuple's opening '(' */", expression)
        self.assertNotIn("/* an untyped lambda parameter defaults to int32 */", expression)
        self.assertNotIn("case TOKEN_OBJECT: //", expression)
        self.assertLessEqual(function_length(statement, "parser_parse_statement"), 500)
        self.assertLessEqual(function_length(expression, "parser_parse_primary"), 500)
        ast_source = (ROOT / "Re.KrtC/src/Compiler/Frontend/Parser/Ast.c").read_text()
        for name in ("ast_destroy_node", "destroy_declaration_node", "destroy_statement_node",
                     "destroy_expression_node"):
            length = function_length(ast_source, name)
            self.assertIsNotNone(length, name)
            self.assertLessEqual(length, 500, name)

    def test_malformed_statement_diagnostics_compile(self):
        if not COMPILER.is_file():
            self.skipTest(f"KrtC compiler not found at {COMPILER}")
        cases = [
            ("int32 main() { var g = function x => x; return 0; }", "expected '(' after 'function'"),
            ("int32 main() { if 1 { } return 0; }", "expected '(' after 'if'"),
        ]
        for source, expected in cases:
            with tempfile.TemporaryDirectory(prefix="kairote-w4-") as directory:
                work = Path(directory)
                libs = work / "libs"
                if not libs.exists() and (ROOT / "libs").is_dir():
                    libs.symlink_to(ROOT / "libs")
                source_path = work / "Main.krt"
                binary = work / "Main"
                source_path.write_text(source)
                result = subprocess.run([str(COMPILER), str(source_path), "output", str(binary)], cwd=work,
                                        capture_output=True, text=True, timeout=60)
                output = result.stdout + result.stderr
                self.assertNotEqual(result.returncode, 0, output + source)
                self.assertIn(expected, output, output + source)
                self.assertFalse(binary.exists(), output)


if __name__ == "__main__":
    unittest.main()
