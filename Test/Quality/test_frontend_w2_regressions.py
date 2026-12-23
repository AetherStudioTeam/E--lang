"""Regression tests for Wave 2 Re.KrtC frontend fixes."""
import os
from pathlib import Path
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

LEXER_HARNESS = r'''
#include "Compiler/Frontend/Lexer/Tokenizer.h"
#include <stdio.h>
#include <stdlib.h>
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

static void check_non_ascii_iterative(void) {
    int pairs = 120000;
    char* source = (char*)malloc((size_t)pairs * 2 + 1);
    CHECK(source != NULL, "allocation failed");
    if (!source) {
        return;
    }
    for (int i = 0; i < pairs; i++) {
        source[i * 2] = (char)0xC3;
        source[i * 2 + 1] = (char)0xA9;
    }
    source[pairs * 2] = '\0';
    Lexer* lexer = lexer_create(source);
    CHECK(lexer != NULL, "lexer create failed");
    if (lexer) {
        Token token = lexer_next_token(lexer);
        CHECK(token.type == TOKEN_EOF, "non-ascii token type=%d", (int)token.type);
        CHECK(lexer->error_count == pairs, "non-ascii errors=%d", lexer->error_count);
        lexer_destroy(lexer);
    }
    free(source);
}

static void check_peek_error_state(void) {
    Lexer* lexer = lexer_create("\"unterminated");
    Token peeked = lexer_peek_token(lexer);
    CHECK(peeked.type == TOKEN_EOF, "peek type=%d", (int)peeked.type);
    CHECK(lexer->error_count == 0, "peek mutated error_count=%d", lexer->error_count);
    CHECK(lexer->error_line == 0 && lexer->error_message[0] == '\0', "peek mutated error state");
    Token real = lexer_next_token(lexer);
    CHECK(real.type == TOKEN_EOF && lexer->error_count == 1, "real type=%d errors=%d", (int)real.type,
          lexer->error_count);
    CHECK(strstr(lexer->error_message, "unterminated string literal") != NULL, "message=%s", lexer->error_message);
    Token again = lexer_peek_token(lexer);
    CHECK(again.type == TOKEN_EOF && lexer->error_count == 1, "peek after error count=%d", lexer->error_count);
    lexer_destroy(lexer);

    lexer = lexer_create("/* unterminated");
    Token nth = lexer_peek_nth_token(lexer, 1);
    CHECK(nth.type == TOKEN_EOF, "nth peek type=%d", (int)nth.type);
    CHECK(lexer->error_count == 0 && lexer->error_message[0] == '\0', "nth peek mutated error state");
    real = lexer_next_token(lexer);
    CHECK(real.type == TOKEN_EOF && lexer->error_count == 1, "block comment errors=%d", lexer->error_count);
    CHECK(strstr(lexer->error_message, "unterminated block comment") != NULL, "message=%s", lexer->error_message);
    lexer_destroy(lexer);
}

static void expect_string_ok(const char* source, const char* expected, size_t expected_len) {
    Lexer* lexer = lexer_create(source);
    Token token = lexer_next_token(lexer);
    CHECK(token.type == TOKEN_STRING && lexer->error_count == 0, "source=%s type=%d errors=%d", source,
          (int)token.type, lexer->error_count);
    CHECK(token.value && strlen(token.value) == expected_len && memcmp(token.value, expected, expected_len) == 0,
          "source=%s value mismatch", source);
    lexer_destroy(lexer);
}

static void expect_string_error(const char* source, const char* message) {
    Lexer* lexer = lexer_create(source);
    Token token = lexer_next_token(lexer);
    CHECK(token.type == TOKEN_EOF, "source=%s type=%d", source, (int)token.type);
    CHECK(lexer->error_count == 1, "source=%s errors=%d", source, lexer->error_count);
    CHECK(strstr(lexer->error_message, message) != NULL, "source=%s message=%s", source, lexer->error_message);
    lexer_destroy(lexer);
}

static void check_unicode_and_nul_escapes(void) {
    expect_string_ok("\"\\u4E2D\"", "\xE4\xB8\xAD", 3);
    expect_string_ok("\"\\U0001F600\"", "\xF0\x9F\x98\x80", 4);
    expect_string_ok("\"\\u0041\"", "A", 1);
    expect_string_ok("\"\\x41\"", "A", 1);
    expect_string_error("\"\\u12\"", "invalid Unicode escape sequence");
    expect_string_error("\"\\u12G4\"", "invalid Unicode escape sequence");
    expect_string_error("\"\\uD800\"", "invalid Unicode escape sequence");
    expect_string_error("\"\\uDFFF\"", "invalid Unicode escape sequence");
    expect_string_error("\"\\U0000D800\"", "invalid Unicode escape sequence");
    expect_string_error("\"\\U00110000\"", "invalid Unicode escape sequence");
    expect_string_error("\"\\UFFFFFFFF\"", "invalid Unicode escape sequence");
    expect_string_error("\"a\\0b\"", "NUL character is not allowed in string literals");
    expect_string_error("\"a\\x00b\"", "NUL character is not allowed in string literals");
    expect_string_error("\"a\\u0000b\"", "NUL character is not allowed in string literals");
    expect_string_error("\"a\\U00000000b\"", "NUL character is not allowed in string literals");

    Lexer* lexer = lexer_create("'\\0'");
    Token token = lexer_next_token(lexer);
    CHECK(token.type == TOKEN_CHAR_LITERAL && token.value && token.value[0] == '\0' && lexer->error_count == 0,
          "char NUL type=%d errors=%d", (int)token.type, lexer->error_count);
    lexer_destroy(lexer);
}

int main(void) {
    check_non_ascii_iterative();
    check_peek_error_state();
    check_unicode_and_nul_escapes();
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
        return find_node(node->data.variable_decl.value, type);
    case AST_UNSAFE_CALL:
        return find_node(node->data.unsafe_call.expression, type);
    case AST_FIXED_STATEMENT:
        return find_node(node->data.fixed_statement.body, type);
    case AST_IF_STATEMENT:
        return find_node(node->data.if_stmt.then_branch, type);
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

typedef struct {
    const char* member;
    KrtTokenType base_op;
    ASTNode* found;
} AssignSearch;

static bool find_member_compound_visitor(ASTNode* node, void* context) {
    AssignSearch* search = (AssignSearch*)context;
    if (node->type == AST_BINARY_OPERATION && node->data.binary_op.operator == TOKEN_ASSIGN &&
        node->data.binary_op.left && node->data.binary_op.left->type == AST_MEMBER_ACCESS &&
        strcmp(node->data.binary_op.left->data.member_access.member_name, search->member) == 0 &&
        node->data.binary_op.right && node->data.binary_op.right->type == AST_BINARY_OPERATION &&
        node->data.binary_op.right->data.binary_op.operator == search->base_op) {
        search->found = node;
        return false;
    }
    return true;
}

static ASTNode* find_member_compound(ASTNode* program, const char* member, KrtTokenType base_op) {
    AssignSearch search = {member, base_op, NULL};
    KrtAstVisit(program, find_member_compound_visitor, &search);
    return search.found;
}

static void check_advance_null(void) {
    parser_advance(NULL);
}

static void check_delegate_validation(void) {
    const char* bad_sources[] = {
        "delegate ; D();",
        "delegate 123 D();",
        "delegate int D(;);",
    };
    for (size_t i = 0; i < sizeof(bad_sources) / sizeof(bad_sources[0]); i++) {
        Parser* parser = NULL;
        Lexer* lexer = NULL;
        ASTNode* program = parse_source(bad_sources[i], &parser, &lexer);
        CHECK(program != NULL && parser && parser->error_count > 0, "delegate bad source=%s errors=%d",
              bad_sources[i], parser ? parser->error_count : -1);
        destroy_parse(parser, lexer);
    }
    Parser* parser = NULL;
    Lexer* lexer = NULL;
    ASTNode* program = parse_source("delegate int D(int x);", &parser, &lexer);
    CHECK(program && parser && parser->error_count == 0, "delegate valid errors=%d", parser ? parser->error_count : -1);
    ASTNode* delegate = find_node(program, AST_DELEGATE_DECLARATION);
    CHECK(delegate && delegate->data.delegate_decl.return_type == TOKEN_INT32, "delegate return type");
    CHECK(delegate && delegate->data.delegate_decl.parameter_count == 1 &&
              delegate->data.delegate_decl.parameter_types[0] == TOKEN_INT32 &&
              strcmp(delegate->data.delegate_decl.parameters[0], "x") == 0,
          "delegate parameters");
    destroy_parse(parser, lexer);
}

static void check_fixed_declaration(void) {
    Parser* parser = NULL;
    Lexer* lexer = NULL;
    ASTNode* program = parse_source(
        "int main(){ unsafe(using krt.mem;){ fixed(byte* p = b) { p[0] = 7; } } }", &parser, &lexer);
    CHECK(program && parser && parser->error_count == 0, "fixed decl errors=%d", parser ? parser->error_count : -1);
    ASTNode* fixed = find_node(program, AST_FIXED_STATEMENT);
    CHECK(fixed && fixed->data.fixed_statement.variable_name &&
              strcmp(fixed->data.fixed_statement.variable_name, "p") == 0,
          "fixed variable name");
    CHECK(fixed && fixed->declared_type.token == TOKEN_UINT8 && fixed->declared_type.pointer_depth == 1,
          "fixed declared type token=%d depth=%u", fixed ? (int)fixed->declared_type.token : -1,
          fixed ? fixed->declared_type.pointer_depth : 0);
    CHECK(fixed && fixed->data.fixed_statement.expression &&
              fixed->data.fixed_statement.expression->type == AST_IDENTIFIER &&
              strcmp(fixed->data.fixed_statement.expression->data.identifier_name, "b") == 0,
          "fixed expression");
    destroy_parse(parser, lexer);

    program = parse_source("int main(){ fixed(b) { } }", &parser, &lexer);
    CHECK(program && parser && parser->error_count == 0, "fixed plain errors=%d", parser ? parser->error_count : -1);
    fixed = find_node(program, AST_FIXED_STATEMENT);
    CHECK(fixed && fixed->data.fixed_statement.variable_name == NULL, "fixed plain variable name");
    destroy_parse(parser, lexer);

    program = parse_source("int main(){ fixed(Box<int32>* p = b) { } }", &parser, &lexer);
    CHECK(program && parser && parser->error_count == 0, "fixed generic errors=%d", parser ? parser->error_count : -1);
    fixed = find_node(program, AST_FIXED_STATEMENT);
    CHECK(fixed && fixed->data.fixed_statement.variable_name &&
              strcmp(fixed->data.fixed_statement.variable_name, "p") == 0,
          "fixed generic name");
    CHECK(fixed && fixed->declared_type.token == TOKEN_IDENTIFIER && fixed->declared_type.type_name &&
              strcmp(fixed->declared_type.type_name, "Box<int32>") == 0 && fixed->declared_type.pointer_depth == 1,
          "fixed generic type");
    destroy_parse(parser, lexer);
}

static void check_member_compound_assignment(void) {
    Parser* parser = NULL;
    Lexer* lexer = NULL;
    ASTNode* program = parse_source(
        "struct Pair { public int64 first; public int64 second; }"
        "void f(Pair value) { value.first += 7; value.second -= 3; value.second *= 2; value.first <<= 1; }",
        &parser, &lexer);
    CHECK(program && parser && parser->error_count == 0, "member compound errors=%d",
          parser ? parser->error_count : -1);
    CHECK(find_member_compound(program, "first", TOKEN_PLUS) != NULL, "member += lowering");
    CHECK(find_member_compound(program, "second", TOKEN_MINUS) != NULL, "member -= lowering");
    CHECK(find_member_compound(program, "second", TOKEN_MULTIPLY) != NULL, "member *= lowering");
    CHECK(find_member_compound(program, "first", TOKEN_LSHIFT) != NULL, "member <<= lowering");
    destroy_parse(parser, lexer);
}

static void check_switch_recovery(void) {
    Parser* parser = NULL;
    Lexer* lexer = NULL;
    ASTNode* program = parse_source(
        "int main(){ switch(1){ case 1: @; case 2: return 2; default: return 3; } }", &parser, &lexer);
    CHECK(program && parser && parser->error_count > 0, "switch recovery errors=%d",
          parser ? parser->error_count : -1);
    ASTNode* sw = find_node(program, AST_SWITCH_STATEMENT);
    CHECK(sw && sw->data.switch_stmt.case_count == 2, "switch case_count=%d",
          sw ? sw->data.switch_stmt.case_count : -1);
    CHECK(sw && sw->data.switch_stmt.default_case != NULL, "switch default missing");
    destroy_parse(parser, lexer);
}

static void check_interpolated_strings(void) {
    char source[4096];
    char expected[3001];
    memset(expected, 'a', 3000);
    expected[3000] = '\0';
    snprintf(source, sizeof(source), "int main(){ string s = $\"%s{x}tail\"; }", expected);
    Parser* parser = NULL;
    Lexer* lexer = NULL;
    ASTNode* program = parse_source(source, &parser, &lexer);
    CHECK(program && parser && parser->error_count == 0, "interpolation long errors=%d",
          parser ? parser->error_count : -1);
    ASTNode* interp = find_node(program, AST_INTERPOLATED_STRING);
    CHECK(interp && interp->data.interpolated_string.part_count == 2 &&
              interp->data.interpolated_string.expression_count == 1,
          "interpolation counts parts=%d exprs=%d", interp ? interp->data.interpolated_string.part_count : -1,
          interp ? interp->data.interpolated_string.expression_count : -1);
    CHECK(interp && interp->data.interpolated_string.string_parts[0] &&
              strlen(interp->data.interpolated_string.string_parts[0]) == 3000 &&
              memcmp(interp->data.interpolated_string.string_parts[0], expected, 3000) == 0,
          "interpolation long part truncated");
    CHECK(interp && interp->data.interpolated_string.string_parts[1] &&
              strcmp(interp->data.interpolated_string.string_parts[1], "tail") == 0,
          "interpolation tail part");
    destroy_parse(parser, lexer);

    memset(expected, 'b', 2500);
    expected[2500] = '\0';
    snprintf(source, sizeof(source), "int main(){ string s = $\"head{x}%s\"; }", expected);
    program = parse_source(source, &parser, &lexer);
    CHECK(program && parser && parser->error_count == 0, "interpolation tail errors=%d",
          parser ? parser->error_count : -1);
    interp = find_node(program, AST_INTERPOLATED_STRING);
    CHECK(interp && interp->data.interpolated_string.part_count == 2 &&
              interp->data.interpolated_string.string_parts[1] &&
              strlen(interp->data.interpolated_string.string_parts[1]) == 2500 &&
              memcmp(interp->data.interpolated_string.string_parts[1], expected, 2500) == 0,
          "interpolation long tail truncated");
    destroy_parse(parser, lexer);

    const char* bad_holes[] = {"$\"{1 2}\"", "$\"{1 + 2 garbage}\"", "$\"{a b}\""};
    for (size_t i = 0; i < sizeof(bad_holes) / sizeof(bad_holes[0]); i++) {
        char bad_source[128];
        snprintf(bad_source, sizeof(bad_source), "int main(){ string s = %s; }", bad_holes[i]);
        program = parse_source(bad_source, &parser, &lexer);
        CHECK(program && parser && parser->error_count > 0, "interpolation bad hole=%s errors=%d", bad_holes[i],
              parser ? parser->error_count : -1);
        destroy_parse(parser, lexer);
    }

    program = parse_source("int main(){ string s = $\"{1}\"; }", &parser, &lexer);
    CHECK(program && parser && parser->error_count == 0, "interpolation single errors=%d",
          parser ? parser->error_count : -1);
    interp = find_node(program, AST_INTERPOLATED_STRING);
    CHECK(interp && interp->data.interpolated_string.expression_count == 1, "interpolation single expr");
    destroy_parse(parser, lexer);
}

static void check_lambda_parameters(void) {
    Parser* parser = NULL;
    Lexer* lexer = NULL;
    ASTNode* program = parse_source("int main(){ var f = function(int32 a int32 b) => a + b; }", &parser, &lexer);
    CHECK(program && parser && parser->error_count > 0, "lambda missing comma errors=%d",
          parser ? parser->error_count : -1);
    destroy_parse(parser, lexer);

    program = parse_source("int main(){ var f = function(a b c) => a; }", &parser, &lexer);
    CHECK(program && parser && parser->error_count > 0, "lambda bare missing comma errors=%d",
          parser ? parser->error_count : -1);
    destroy_parse(parser, lexer);

    program = parse_source("int main(){ var f = function(int32 a, int32 b) => a + b; }", &parser, &lexer);
    CHECK(program && parser && parser->error_count == 0, "lambda valid errors=%d", parser ? parser->error_count : -1);
    ASTNode* lambda = find_node(program, AST_LAMBDA_EXPRESSION);
    CHECK(lambda && lambda->data.lambda_expr.parameter_count == 2, "lambda parameter count");
    destroy_parse(parser, lexer);

    program = parse_source("int main(){ var f = function(ref int64 second) => second; }", &parser, &lexer);
    CHECK(program && parser && parser->error_count == 0, "lambda ref errors=%d", parser ? parser->error_count : -1);
    lambda = find_node(program, AST_LAMBDA_EXPRESSION);
    CHECK(lambda && lambda->data.lambda_expr.parameter_count == 1 &&
              strcmp(lambda->data.lambda_expr.parameters[0], "second") == 0 &&
              lambda->data.lambda_expr.parameter_types[0].token == TOKEN_INT64 &&
              lambda->data.lambda_expr.parameter_types[0].is_ref,
          "lambda ref parameter");
    destroy_parse(parser, lexer);
}

static void check_object_cast_lookahead(void) {
    const char* sources[] = {
        "int main(){ object o = (object)x; }",
        "int main(){ object o = (object*)x; }",
        "int main(){ object o = (object[])x; }",
    };
    bool pointer[] = {false, true, true};
    for (size_t i = 0; i < sizeof(sources) / sizeof(sources[0]); i++) {
        Parser* parser = NULL;
        Lexer* lexer = NULL;
        ASTNode* program = parse_source(sources[i], &parser, &lexer);
        CHECK(program && parser && parser->error_count == 0, "object cast source=%s errors=%d", sources[i],
              parser ? parser->error_count : -1);
        ASTNode* cast = find_node(program, AST_CAST_EXPRESSION);
        CHECK(cast && cast->data.cast_expr.target_type == TOKEN_OBJECT &&
                  cast->data.cast_expr.target_is_pointer == pointer[i],
              "object cast source=%s", sources[i]);
        destroy_parse(parser, lexer);
    }
}

static void check_source_type_depth(void) {
    char source[16384];
    char type[8192];
    strcpy(type, "int32");
    for (int i = 0; i < 70; i++) {
        char next[16384];
        snprintf(next, sizeof(next), "fn(%s)->int32", type);
        memcpy(type, next, strlen(next) + 1);
    }
    snprintf(source, sizeof(source), "int main(){ return sizeof(%s); }", type);
    Parser* parser = NULL;
    Lexer* lexer = NULL;
    ASTNode* program = parse_source(source, &parser, &lexer);
    CHECK(program && parser && parser->error_count > 0, "deep fn type errors=%d", parser ? parser->error_count : -1);
    destroy_parse(parser, lexer);

    strcpy(type, "int32");
    for (int i = 0; i < 10; i++) {
        char next[16384];
        snprintf(next, sizeof(next), "fn(%s)->int32", type);
        memcpy(type, next, strlen(next) + 1);
    }
    snprintf(source, sizeof(source), "int main(){ return sizeof(%s); }", type);
    program = parse_source(source, &parser, &lexer);
    CHECK(program && parser && parser->error_count == 0, "shallow fn type errors=%d",
          parser ? parser->error_count : -1);
    destroy_parse(parser, lexer);

    KrtFunctionType functions[70];
    KrtSourceType type70 = {.token = TOKEN_INT32};
    for (int i = 0; i < 70; i++) {
        functions[i].result = type70;
        functions[i].parameters = NULL;
        functions[i].parameter_count = 0;
        type70 = (KrtSourceType){.token = TOKEN_FN, .function = &functions[i]};
    }
    ASTNode node = {.type = AST_NUMBER, .declared_type = type70};
    KrtArena* arena = KrtArenaCreateLocal(16384);
    CHECK(arena != NULL, "arena create failed");
    if (arena) {
        CHECK(KrtAstClone(arena, &node) == NULL, "deep clone should fail");
        KrtArenaDestroy(arena);
    }
    KrtSourceType type10 = {.token = TOKEN_INT32};
    for (int i = 0; i < 10; i++) {
        functions[i].result = type10;
        functions[i].parameters = NULL;
        functions[i].parameter_count = 0;
        type10 = (KrtSourceType){.token = TOKEN_FN, .function = &functions[i]};
    }
    ASTNode shallow = {.type = AST_NUMBER, .declared_type = type10};
    arena = KrtArenaCreateLocal(16384);
    CHECK(arena != NULL, "arena create failed");
    if (arena) {
        ASTNode* copy = KrtAstClone(arena, &shallow);
        CHECK(copy && copy->declared_type.function != &functions[9], "shallow clone failed");
        KrtSourceType cloned = KrtSourceTypeClone(arena, type10);
        CHECK(cloned.function && cloned.function != &functions[9], "source type clone failed");
        KrtArenaDestroy(arena);
    }
}

static bool count_visitor(ASTNode* node, void* context) {
    (void)node;
    (*(int*)context)++;
    return true;
}

static void check_static_variable_visit(void) {
    ASTNode value = {.type = AST_NUMBER};
    ASTNode size = {.type = AST_NUMBER};
    ASTNode root = {.type = AST_STATIC_VARIABLE_DECLARATION};
    root.data.static_variable_decl.value = &value;
    root.data.static_variable_decl.array_size = &size;
    int count = 0;
    KrtAstVisit(&root, count_visitor, &count);
    CHECK(count == 3, "static variable visit count=%d", count);

    ASTNode variable = {.type = AST_VARIABLE_DECLARATION};
    variable.data.variable_decl.value = &value;
    variable.data.variable_decl.array_size = &size;
    count = 0;
    KrtAstVisit(&variable, count_visitor, &count);
    CHECK(count == 3, "variable visit count=%d", count);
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

static void report_parser_error(void* context) {
    Parser* parser = (Parser*)context;
    parser_report_error(parser, 12, 3, "boom %d", 7);
}

static void print_error_report(void* context) {
    KrtErrorReportPrint((KrtErrorReport*)context);
}

static void check_error_formats(void) {
    Lexer* lexer = lexer_create("");
    Parser* parser = parser_create(lexer);
    const char* long_path = "a/very/long/path/that/exceeds/the/old/sixty/four/byte/prefix/buffer/LongFileName.krt";
    parser->source_name = long_path;
    char output[4096];
    capture_stderr(report_parser_error, parser, output, sizeof(output));
    char expected[1024];
    snprintf(expected, sizeof(expected), "[KrtError] %s:12: boom 7\n", long_path);
    CHECK(strstr(output, expected) != NULL, "parser error format: %s", output);
    CHECK(strstr(output, "error:") == NULL, "parser error kept legacy format: %s", output);
    parser_destroy(parser);
    lexer_destroy(lexer);

    KrtErrorReport* report = KrtErrorReportCreate();
    KrtErrorReportSetFilePath(report, "/tmp/some/very/long/path/that/exceeds/the/old/prefix/buffer/ReportFile.krt");
    KrtErrorReportAdd(report, KRT_ERROR_ERROR, KRT_ERROR_STAGE_SEMANTIC, 5, 2, "bad thing", "");
    KrtErrorReportAdd(report, KRT_ERROR_WARNING, KRT_ERROR_STAGE_SEMANTIC, 6, 1, "careful", "");
    capture_stderr(print_error_report, report, output, sizeof(output));
    CHECK(strstr(output, "[KrtError] ReportFile.krt:5: bad thing\n") != NULL, "report error format: %s", output);
    CHECK(strstr(output, "[KRT_WARNING] ReportFile.krt:6: careful\n") != NULL, "report warning format: %s", output);
    CHECK(strstr(output, "error:") == NULL, "report kept legacy format: %s", output);
    KrtErrorReportDestroy(report);
}

int main(void) {
    check_advance_null();
    check_delegate_validation();
    check_fixed_declaration();
    check_member_compound_assignment();
    check_switch_recovery();
    check_interpolated_strings();
    check_lambda_parameters();
    check_object_cast_lookahead();
    check_source_type_depth();
    check_static_variable_visit();
    check_error_formats();
    return failures ? 1 : 0;
}
'''


def no_core():
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))


class FrontendW2Regressions(unittest.TestCase):
    def run_harness(self, source, sources):
        compiler = os.environ.get("CC", "cc")
        with tempfile.TemporaryDirectory(prefix="kairote-w2-harness-") as directory:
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

    def check_program(self, source, error=None, run=True, expected_exit=0):
        if not COMPILER.is_file():
            self.skipTest(f"KrtC compiler not found at {COMPILER}")
        with tempfile.TemporaryDirectory(prefix="kairote-w2-") as directory:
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
            self.assertNotIn("[KrtMemoryError]", output, output + source)
            self.assertNotIn("AddressSanitizer", output, output + source)
            self.assertNotIn("runtime error:", output, output + source)
            if error is not None:
                self.assertNotEqual(result.returncode, 0, output + source)
                self.assertIn(error, output, output + source)
                self.assertFalse(binary.exists(), output)
                return
            self.assertEqual(result.returncode, 0, output + source)
            if not run:
                return
            try:
                executed = subprocess.run([str(binary)], capture_output=True, text=True, timeout=10,
                                          preexec_fn=no_core)
            except OSError as exc:
                self.skipTest(f"compiled binary cannot execute on this host: {exc}")
            self.assertEqual(executed.returncode, expected_exit,
                             f"exit={executed.returncode}\n{source}\n{executed.stderr}")

    def test_lexer_w2_regressions(self):
        self.run_harness(LEXER_HARNESS, LEXER_SOURCES)

    def test_parser_w2_regressions(self):
        self.run_harness(PARSER_HARNESS, PARSER_SOURCES)

    def test_member_compound_assignment_compiles_and_runs(self):
        self.check_program("""
struct Pair { public int64 first; public int64 second; }
int32 main() {
    Pair value;
    value.first = 5;
    value.first += 7;
    value.second -= 3;
    value.second *= 2;
    if (value.first != 12 || value.second != -6) { return 1; }
    return 0;
}
""")

    def test_fixed_declaration_compiles(self):
        self.check_program("""
int32 main() {
    unsafe(using krt.mem;) {
        byte[] b = new byte[1];
        fixed(byte* p = b) { }
        return 0;
    }
}
""")

    def test_interpolation_long_segments_compile_and_run(self):
        prefix = "abc" * 1000
        suffix = "xyz" * 900
        self.check_program(
            f'using System.String;\nint32 main(){{string x="1";string s=$"{prefix}{{x}}{suffix}";'
            f'return StringOps.Length(s)=={len(prefix) + 1 + len(suffix)}?0:1;}}')

    def test_unicode_and_nul_escape_diagnostics(self):
        cases = [
            ('int32 main(){string s="a\\0b";return 0;}', "NUL character is not allowed in string literals"),
            ('int32 main(){string s="a\\x00b";return 0;}', "NUL character is not allowed in string literals"),
            ('int32 main(){string s="a\\u0000b";return 0;}', "NUL character is not allowed in string literals"),
            ('int32 main(){string s="\\u12";return 0;}', "invalid Unicode escape sequence"),
            ('int32 main(){string s="\\uD800";return 0;}', "invalid Unicode escape sequence"),
            ('int32 main(){string s="\\U00110000";return 0;}', "invalid Unicode escape sequence"),
            ('int32 main(){string s="\\UFFFFFFFF";return 0;}', "invalid Unicode escape sequence"),
        ]
        for source, diagnostic in cases:
            with self.subTest(source=source):
                self.check_program(source, error=diagnostic, run=False)

    def test_delegate_lambda_and_keyword_diagnostics(self):
        cases = [
            ("int main(){ delegate ; D(); return 0; }", "expected return type after 'delegate'"),
            ("int main(){ delegate 123 D(); return 0; }", "expected return type after 'delegate'"),
            ("int main(){ delegate int D(;); return 0; }", "expected parameter type in delegate"),
            ("int main(){ var f = function(int32 a int32 b) => a + b; return 0; }",
             "expected ',' or ')' after lambda parameter"),
            ("int main(){ lock(1){ return 0; } }", "'lock' is not supported by this compiler"),
            ("int main(){ yield return 1; return 0; }", "'yield' is not supported by this compiler"),
            ("int main(){ async int32 F(){ return 0; } return 0; }",
             "'async' is not supported by this compiler"),
            ("int main(){ template int32 x = 1; return 0; }", "'template' is not supported by this compiler"),
            ("int main(){ match(1){ } return 0; }", "'match' is not supported by this compiler"),
            ("int main(){ with(x){ } return 0; }", "'with' is not supported by this compiler"),
            ("int main(){ when(1){ } return 0; }", "'when' is not supported by this compiler"),
        ]
        for source, diagnostic in cases:
            with self.subTest(source=source):
                self.check_program(source, error=diagnostic, run=False)

    def test_object_cast_compiles_and_runs(self):
        self.check_program("""
int32 main() {
    int32 x = 7;
    object o = (object)x;
    int32 y = (int32)o;
    return y == 7 ? 0 : 1;
}
""")

    def test_deep_fn_type_diagnostic(self):
        type_text = "int32"
        for _ in range(70):
            type_text = f"fn({type_text})->int32"
        self.check_program(f"int main(){{ return sizeof({type_text}); }}",
                           error="Type nesting exceeds 64 levels", run=False)
        shallow = "int32"
        for _ in range(10):
            shallow = f"fn({shallow})->int32"
        self.check_program(f"int main(){{ return sizeof({shallow}); }}", run=False)

    def test_diagnostics_use_devstand_format(self):
        if not COMPILER.is_file():
            self.skipTest(f"KrtC compiler not found at {COMPILER}")
        with tempfile.TemporaryDirectory(prefix="kairote-w2-diag-") as directory:
            work = Path(directory)
            source_path = work / "Main.krt"
            source_path.write_text("int main(){ int32 x = ; return 0; }\n")
            result = subprocess.run([str(COMPILER), str(source_path), "output", str(work / "Main")], cwd=work,
                                    capture_output=True, text=True, timeout=60)
            output = result.stdout + result.stderr
            self.assertNotEqual(result.returncode, 0, output)
            self.assertRegex(output, r"\[KrtError\] .*Main\.krt:1: ")
            self.assertNotIn("error: ", output)

            source_path.write_text("int main(){ return missing; }\n")
            result = subprocess.run([str(COMPILER), str(source_path), "output", str(work / "Main")], cwd=work,
                                    capture_output=True, text=True, timeout=60)
            output = result.stdout + result.stderr
            self.assertNotEqual(result.returncode, 0, output)
            self.assertIn("[KrtError] Main.krt:1: Undefined identifier: missing", output)
            self.assertNotIn("error: ", output)


if __name__ == "__main__":
    unittest.main()
