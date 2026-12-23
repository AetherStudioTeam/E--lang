"""Regression tests for Wave 3 Re.KrtC frontend low bug/memory/error-handling fixes."""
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

static void check_peek_nth_nonpositive(void) {
    Lexer* lexer = lexer_create("alpha beta");
    CHECK(lexer != NULL, "lexer create failed");
    if (!lexer) {
        return;
    }
    Token token = lexer_peek_nth_token(lexer, 0);
    CHECK(token.type == TOKEN_EOF, "peek 0 type=%d", (int)token.type);
    CHECK(token.line == 1 && token.column == 1, "peek 0 pos=%d:%d", token.line, token.column);
    CHECK(lexer->position == 0 && lexer->error_count == 0, "peek 0 mutated lexer");
    token = lexer_peek_nth_token(lexer, -3);
    CHECK(token.type == TOKEN_EOF, "peek -3 type=%d", (int)token.type);
    CHECK(token.line == 1 && token.column == 1, "peek -3 pos=%d:%d", token.line, token.column);
    token = lexer_peek_nth_token(lexer, 1);
    CHECK(token.type == TOKEN_IDENTIFIER && token.value && strcmp(token.value, "alpha") == 0, "peek 1 type=%d",
          (int)token.type);
    token = lexer_peek_nth_token(lexer, 2);
    CHECK(token.type == TOKEN_IDENTIFIER && token.value && strcmp(token.value, "beta") == 0, "peek 2 type=%d",
          (int)token.type);
    CHECK(lexer->position == 0, "peek moved position=%d", lexer->position);
    lexer_destroy(lexer);
}

static void check_reset_clears_error_state(void) {
    Lexer* lexer = lexer_create("\"unterminated");
    CHECK(lexer != NULL, "lexer create failed");
    if (!lexer) {
        return;
    }
    Token token = lexer_next_token(lexer);
    CHECK(token.type == TOKEN_EOF && lexer->error_count == 1, "unterminated type=%d errors=%d", (int)token.type,
          lexer->error_count);
    CHECK(lexer->error_message[0] != '\0', "unterminated message empty");
    lexer_reset(lexer);
    CHECK(lexer->position == 0 && lexer->line == 1 && lexer->column == 1, "reset position=%d line=%d col=%d",
          lexer->position, lexer->line, lexer->column);
    CHECK(lexer->error_count == 0 && lexer->error_line == 0 && lexer->error_message[0] == '\0',
          "reset left error state count=%d line=%d message=%s", lexer->error_count, lexer->error_line,
          lexer->error_message);
    token = lexer_next_token(lexer);
    CHECK(token.type == TOKEN_EOF && lexer->error_count == 1, "rescan type=%d errors=%d", (int)token.type,
          lexer->error_count);
    lexer_reset(NULL);
    lexer_destroy(lexer);
}

static void check_token_type_to_string_complete(void) {
    struct {
        KrtTokenType type;
        const char* name;
    } cases[] = {
        {TOKEN_OBJECT, "OBJECT"},         {TOKEN_MODULO, "MODULO"},
        {TOKEN_FN, "FN"},                 {TOKEN_DO, "DO"},
        {TOKEN_FOREACH, "FOREACH"},       {TOKEN_IN, "IN"},
        {TOKEN_STRUCT, "STRUCT"},         {TOKEN_INTERFACE, "INTERFACE"},
        {TOKEN_ENUM, "ENUM"},             {TOKEN_NAMESPACE, "NAMESPACE"},
        {TOKEN_CHAR, "CHAR"},             {TOKEN_BITWISE_AND, "BITWISE_AND"},
        {TOKEN_BITWISE_OR, "BITWISE_OR"}, {TOKEN_BITWISE_XOR, "BITWISE_XOR"},
        {TOKEN_LSHIFT, "LSHIFT"},         {TOKEN_RSHIFT, "RSHIFT"},
        {TOKEN_POWER, "POWER"},           {TOKEN_NULL_COALESCING, "NULL_COALESCING"},
        {TOKEN_QUESTION_DOT, "QUESTION_DOT"}, {TOKEN_SWITCH, "SWITCH"},
        {TOKEN_CASE, "CASE"},             {TOKEN_BREAK, "BREAK"},
        {TOKEN_CONTINUE, "CONTINUE"},     {TOKEN_DEFAULT, "DEFAULT"},
        {TOKEN_ATTRIBUTE, "ATTRIBUTE"},   {TOKEN_AUTO, "AUTO"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        const char* name = token_type_to_string(cases[i].type);
        CHECK(name && strcmp(name, cases[i].name) == 0, "token %d name=%s expected=%s", (int)cases[i].type,
              name ? name : "(null)", cases[i].name);
    }
    for (int type = 0; type < (int)TOKEN_UNKNOWN; type++) {
        const char* name = token_type_to_string((KrtTokenType)type);
        CHECK(name && strcmp(name, "UNKNOWN") != 0, "token %d still UNKNOWN", type);
    }
    CHECK(strcmp(token_type_to_string(TOKEN_UNKNOWN), "UNKNOWN") == 0, "unknown sentinel");
}

int main(void) {
    check_peek_nth_nonpositive();
    check_reset_clears_error_state();
    check_token_type_to_string_complete();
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
    case AST_UNSAFE_CALL:
        return find_node(node->data.unsafe_call.expression, type);
    case AST_IF_STATEMENT:
        return find_node(node->data.if_stmt.then_branch, type);
    case AST_FOREACH_STATEMENT:
        return find_node(node->data.foreach_stmt.body, type);
    case AST_SWITCH_STATEMENT:
        return find_node(node->data.switch_stmt.default_case, type);
    case AST_CASE_CLAUSE:
        for (int i = 0; i < node->data.case_clause.statement_count; i++) {
            ASTNode* hit = find_node(node->data.case_clause.statements[i], type);
            if (hit) {
                return hit;
            }
        }
        break;
    case AST_RETURN_STATEMENT:
        return find_node(node->data.return_stmt.value, type);
    case AST_PRINT_STATEMENT:
        for (int i = 0; i < node->data.print_stmt.value_count; i++) {
            ASTNode* hit = find_node(node->data.print_stmt.values[i], type);
            if (hit) {
                return hit;
            }
        }
        break;
    case AST_CALL:
        for (int i = 0; i < node->data.call.argument_count; i++) {
            ASTNode* hit = find_node(node->data.call.arguments[i], type);
            if (hit) {
                return hit;
            }
        }
        break;
    case AST_BINARY_OPERATION:
        return find_node(node->data.binary_op.left, type);
    case AST_CAST_EXPRESSION:
        return find_node(node->data.cast_expr.expression, type);
    case AST_ARRAY_LITERAL:
        for (int i = 0; i < node->data.array_literal.element_count; i++) {
            ASTNode* hit = find_node(node->data.array_literal.elements[i], type);
            if (hit) {
                return hit;
            }
        }
        break;
    case AST_NEW_EXPRESSION:
        for (int i = 0; i < node->data.new_expr.argument_count; i++) {
            ASTNode* hit = find_node(node->data.new_expr.arguments[i], type);
            if (hit) {
                return hit;
            }
        }
        break;
    case AST_NEW_ARRAY_EXPRESSION:
        return find_node(node->data.new_array_expr.size, type);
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

static void print_error_report(void* context) {
    KrtErrorReportPrint((KrtErrorReport*)context);
}

static void check_error_report_note_count(void) {
    KrtErrorReport* report = KrtErrorReportCreate();
    KrtErrorReportAdd(report, KRT_ERROR_ERROR, KRT_ERROR_STAGE_SEMANTIC, 1, 1, "bad thing", "");
    KrtErrorReportAdd(report, KRT_ERROR_WARNING, KRT_ERROR_STAGE_SEMANTIC, 2, 1, "careful", "");
    KrtErrorReportAdd(report, KRT_ERROR_NOTE, KRT_ERROR_STAGE_SEMANTIC, 3, 1, "fyi", "");
    CHECK(report->warning_count == 1, "warning_count=%d", report->warning_count);
    char output[4096];
    capture_stderr(print_error_report, report, output, sizeof(output));
    CHECK(strstr(output, " error, ") != NULL, "summary missing error: %s", output);
    CHECK(strstr(output, " warning, ") != NULL, "summary missing warning: %s", output);
    CHECK(strstr(output, " note\n") != NULL, "summary missing note: %s", output);
    CHECK(strstr(output, "warnings") == NULL, "note counted as warning: %s", output);
    KrtErrorReportDestroy(report);

    report = KrtErrorReportCreate();
    KrtErrorReportAdd(report, KRT_ERROR_NOTE, KRT_ERROR_STAGE_SEMANTIC, 1, 1, "fyi", "");
    capture_stderr(print_error_report, report, output, sizeof(output));
    CHECK(strstr(output, "warnings") != NULL, "note-only summary missing warnings: %s", output);
    CHECK(strstr(output, " note\n") != NULL, "note-only summary missing note: %s", output);
    KrtErrorReportDestroy(report);
}

static void check_error_report_source_self_assignment(void) {
    KrtErrorReport* report = KrtErrorReportCreate();
    KrtErrorReportSetSourceCode(report, "line one\nline two");
    const char* current = report->source_code;
    CHECK(current && strcmp(current, "line one\nline two") == 0, "initial source");
    KrtErrorReportSetSourceCode(report, current);
    CHECK(report->source_code == current && strcmp(report->source_code, "line one\nline two") == 0,
          "self assignment corrupted source");
    KrtErrorReportSetSourceCode(report, "replacement");
    CHECK(report->source_code && strcmp(report->source_code, "replacement") == 0, "replacement failed");
    KrtErrorReportSetSourceCode(report, NULL);
    CHECK(report->source_code == NULL, "clear failed");
    KrtErrorReportDestroy(report);
}

static void check_parser_zero_arena(void) {
    Lexer* lexer = lexer_create("int32 main() { return 0; }");
    Parser* parser = lexer ? parser_create_with_arena(lexer, 0) : NULL;
    CHECK(parser != NULL, "parser create failed");
    CHECK(parser && parser->arena != NULL, "zero arena left parser arena NULL");
    ASTNode* program = parser ? parser_parse(parser) : NULL;
    CHECK(program != NULL && parser->error_count == 0, "zero arena parse program=%p errors=%d", (void*)program,
          parser ? parser->error_count : -1);
    destroy_parse(parser, lexer);
    CHECK(parser_create_with_arena(NULL, 0) == NULL, "null lexer accepted");
}

static void check_top_level_unexpected_token(void) {
    Lexer* lexer = lexer_create("@");
    Parser* parser = lexer ? parser_create(lexer) : NULL;
    CHECK(parser != NULL, "parser create failed");
    if (parser) {
        char output[4096];
        int saved = dup(STDERR_FILENO);
        FILE* temporary = tmpfile();
        dup2(fileno(temporary), STDERR_FILENO);
        ASTNode* program = parser_parse(parser);
        fflush(stderr);
        dup2(saved, STDERR_FILENO);
        close(saved);
        rewind(temporary);
        size_t length = fread(output, 1, sizeof(output) - 1, temporary);
        output[length] = '\0';
        fclose(temporary);
        CHECK(program != NULL && parser->error_count == 1, "unknown token errors=%d", parser->error_count);
        CHECK(strstr(output, "unexpected token 'UNKNOWN'") != NULL, "missing unexpected token diagnostic: %s",
              output);
    }
    destroy_parse(parser, lexer);

    ASTNode* program = parse_source("print 1;", &parser, &lexer);
    CHECK(program != NULL && parser && parser->error_count >= 1, "print 1 errors=%d",
          parser ? parser->error_count : -1);
    destroy_parse(parser, lexer);

    program = parse_source("print", &parser, &lexer);
    CHECK(program != NULL && parser && parser->error_count == 1, "print errors=%d",
          parser ? parser->error_count : -1);
    destroy_parse(parser, lexer);
}

static void check_duplicate_default(void) {
    Parser* parser = NULL;
    Lexer* lexer = NULL;
    ASTNode* program = parse_source(
        "int32 f(int32 x) { switch (x) { default: return 1; default: return 2; } return 0; }", &parser, &lexer);
    CHECK(program != NULL && parser && parser->error_count > 0, "duplicate default errors=%d",
          parser ? parser->error_count : -1);
    destroy_parse(parser, lexer);

    program = parse_source("int32 f(int32 x) { switch (x) { case 1: return 1; default: return 2; } }", &parser, &lexer);
    CHECK(program != NULL && parser && parser->error_count == 0, "single default errors=%d",
          parser ? parser->error_count : -1);
    ASTNode* sw = find_node(program, AST_SWITCH_STATEMENT);
    CHECK(sw && sw->data.switch_stmt.default_case != NULL, "single default missing");
    destroy_parse(parser, lexer);
}

static void check_for_increment_failure(void) {
    Parser* parser = NULL;
    Lexer* lexer = NULL;
    ASTNode* program = parse_source("int32 f() { for (int32 i = 0; i < 3; i = ) { } return 0; }", &parser, &lexer);
    CHECK(program != NULL && parser && parser->error_count > 0, "for increment errors=%d",
          parser ? parser->error_count : -1);
    destroy_parse(parser, lexer);
}

static void check_foreach_type_declarations(void) {
    struct {
        const char* source;
        const char* name;
    } cases[] = {
        {"void f() { foreach (var item in routes) { } }", "item"},
        {"void f() { foreach (IValue value in values) { } }", "value"},
        {"void f() { foreach (object x in xs) { } }", "x"},
        {"void f() { foreach (List<int32> item in items) { } }", "item"},
        {"void f() { foreach (byte* p in ptrs) { } }", "p"},
        {"void f() { foreach (x in xs) { } }", "x"},
        {"void f() { foreach (auto value in xs) { } }", "value"},
        {"void f() { foreach (let value in xs) { } }", "value"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        Parser* parser = NULL;
        Lexer* lexer = NULL;
        ASTNode* program = parse_source(cases[i].source, &parser, &lexer);
        CHECK(program != NULL && parser && parser->error_count == 0, "foreach source=%s errors=%d", cases[i].source,
              parser ? parser->error_count : -1);
        ASTNode* loop = find_node(program, AST_FOREACH_STATEMENT);
        CHECK(loop && loop->data.foreach_stmt.var_name &&
                  strcmp(loop->data.foreach_stmt.var_name, cases[i].name) == 0,
              "foreach source=%s name=%s", cases[i].source,
              loop && loop->data.foreach_stmt.var_name ? loop->data.foreach_stmt.var_name : "(null)");
        destroy_parse(parser, lexer);
    }
}

static void check_print_has_newline(void) {
    Parser* parser = NULL;
    Lexer* lexer = NULL;
    ASTNode* program = parse_source("void f() { print(1, 2); }", &parser, &lexer);
    CHECK(program != NULL && parser && parser->error_count == 0, "print errors=%d", parser ? parser->error_count : -1);
    ASTNode* print = find_node(program, AST_PRINT_STATEMENT);
    CHECK(print && print->data.print_stmt.has_newline && print->data.print_stmt.value_count == 2, "print node");
    destroy_parse(parser, lexer);
}

static void check_return_expression_failure(void) {
    Parser* parser = NULL;
    Lexer* lexer = NULL;
    ASTNode* program = parse_source("int32 f() { return ; }", &parser, &lexer);
    CHECK(program != NULL && parser && parser->error_count == 0, "void return errors=%d",
          parser ? parser->error_count : -1);
    ASTNode* ret = find_node(program, AST_RETURN_STATEMENT);
    CHECK(ret && ret->data.return_stmt.value == NULL, "void return node");
    destroy_parse(parser, lexer);

    program = parse_source("int32 f() { return 1 + ; }", &parser, &lexer);
    CHECK(program != NULL && parser && parser->error_count == 1, "bad return errors=%d",
          parser ? parser->error_count : -1);
    CHECK(find_node(program, AST_RETURN_STATEMENT) == NULL, "bad return still produced node");
    destroy_parse(parser, lexer);
}

static void check_unsafe_block_failure(void) {
    Parser* parser = NULL;
    Lexer* lexer = NULL;
    ASTNode* program = parse_source("void f() { unsafe(using krt.mem;) {", &parser, &lexer);
    CHECK(program != NULL && parser && parser->error_count > 0, "unsafe eof errors=%d",
          parser ? parser->error_count : -1);
    CHECK(find_node(program, AST_UNSAFE_CALL) == NULL, "unsafe eof produced node");
    destroy_parse(parser, lexer);

    program = parse_source("void f() { unsafe(using krt.mem;) { } }", &parser, &lexer);
    CHECK(program != NULL && parser && parser->error_count == 0, "unsafe valid errors=%d",
          parser ? parser->error_count : -1);
    ASTNode* unsafe = find_node(program, AST_UNSAFE_CALL);
    CHECK(unsafe && unsafe->data.unsafe_call.expression != NULL, "unsafe valid node");
    destroy_parse(parser, lexer);
}

static void check_array_cast_lookahead(void) {
    Parser* parser = NULL;
    Lexer* lexer = NULL;
    ASTNode* program = parse_source("int32 f(int32[] a) { return (int32[])a; }", &parser, &lexer);
    CHECK(program != NULL && parser && parser->error_count == 0, "array cast errors=%d",
          parser ? parser->error_count : -1);
    ASTNode* cast = find_node(program, AST_CAST_EXPRESSION);
    CHECK(cast && cast->data.cast_expr.target_is_pointer && cast->data.cast_expr.target_type == TOKEN_INT32,
          "array cast node");
    destroy_parse(parser, lexer);

    program = parse_source("int32 f(int32 x) { return (int32[5)])x; }", &parser, &lexer);
    CHECK(program != NULL && parser && parser->error_count > 0, "malformed array cast errors=%d",
          parser ? parser->error_count : -1);
    CHECK(find_node(program, AST_CAST_EXPRESSION) == NULL, "malformed array cast produced cast node");
    destroy_parse(parser, lexer);
}

static void check_ast_visit_null_visitor(void) {
    ASTNode node = {.type = AST_NUMBER};
    KrtAstVisit(&node, NULL, NULL);
    KrtAstVisit(NULL, NULL, NULL);
}

static void check_call_position(void) {
    Parser* parser = NULL;
    Lexer* lexer = NULL;
    ASTNode* program = parse_source("int32 main() {\n    foo(1)\n    ;\n    return 0;\n}", &parser, &lexer);
    CHECK(program != NULL && parser && parser->error_count == 0, "call position errors=%d",
          parser ? parser->error_count : -1);
    ASTNode* call = find_node(program, AST_CALL);
    CHECK(call && call->line == 2 && call->col == 10, "call position=%d:%d", call ? call->line : -1,
          call ? call->col : -1);
    destroy_parse(parser, lexer);
}

static int count_occurrences(const char* text, const char* needle) {
    int count = 0;
    size_t length = strlen(needle);
    for (const char* cursor = text; (cursor = strstr(cursor, needle)) != NULL; cursor += length) {
        count++;
    }
    return count;
}

static void check_duplicate_diagnostics(void) {
    struct {
        const char* source;
        const char* message;
        const char* absent;
        int errors;
    } cases[] = {
        {"int32 main() { f(x: ); return 0; }", "malformed call argument list", NULL, 2},
        {"int32 main() { f(x: 1, y: ); return 0; }", "malformed call argument list", NULL, 2},
        {"int32 main() { f(1 + ); return 0; }", "Expected right operand of binary operator",
         "malformed call argument list", 2},
        {"int32 main() { 1 + ; return 0; }", "Expected right operand of binary operator", NULL, 1},
        {"int32 main() { stackalloc int32[1 + ]; return 0; }", "Expected right operand of binary operator",
         "expected stackalloc", 1},
        {"int32 main() { [1, ]; return 0; }", "expected an expression", "malformed array literal", 1},
        {"int32 main() { new Foo[]; return 0; }", "expected an expression", "expected ']' after array size", 1},
        {"int32 main() { new Foo(1 + ); return 0; }", "Expected right operand of binary operator",
         "expected constructor argument", 1},
        {"int32 main() { new int32[]; return 0; }", "expected an expression", "expected array size expression", 1},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        Lexer* lexer = lexer_create(cases[i].source);
        Parser* parser = lexer ? parser_create(lexer) : NULL;
        char output[4096];
        output[0] = '\0';
        ASTNode* program = NULL;
        if (parser) {
            int saved = dup(STDERR_FILENO);
            FILE* temporary = tmpfile();
            dup2(fileno(temporary), STDERR_FILENO);
            program = parser_parse(parser);
            fflush(stderr);
            dup2(saved, STDERR_FILENO);
            close(saved);
            rewind(temporary);
            size_t length = fread(output, 1, sizeof(output) - 1, temporary);
            output[length] = '\0';
            fclose(temporary);
        }
        CHECK(program != NULL && parser && parser->error_count == cases[i].errors, "source=%s errors=%d expected=%d",
              cases[i].source, parser ? parser->error_count : -1, cases[i].errors);
        CHECK(count_occurrences(output, cases[i].message) == 1, "source=%s missing/duplicate=%s output=%s",
              cases[i].source, cases[i].message, output);
        if (cases[i].absent) {
            CHECK(strstr(output, cases[i].absent) == NULL, "source=%s duplicate=%s output=%s", cases[i].source,
                  cases[i].absent, output);
        }
        destroy_parse(parser, lexer);
    }
}

static void check_global_scope_long_identifier(void) {
    char source[1024];
    char long_name[601];
    memset(long_name, 'a', 600);
    long_name[600] = '\0';
    snprintf(source, sizeof(source), "int32 main() { global::%s; return 0; }", long_name);
    Parser* parser = NULL;
    Lexer* lexer = NULL;
    ASTNode* program = parse_source(source, &parser, &lexer);
    CHECK(program != NULL && parser && parser->error_count == 0, "global long errors=%d",
          parser ? parser->error_count : -1);
    ASTNode* ident = find_node(program, AST_IDENTIFIER);
    CHECK(ident && ident->data.identifier_name && strlen(ident->data.identifier_name) == 608 &&
              strncmp(ident->data.identifier_name, "global::", 8) == 0 &&
              strcmp(ident->data.identifier_name + 8, long_name) == 0,
          "global long length=%zu", ident && ident->data.identifier_name ? strlen(ident->data.identifier_name) : 0);
    destroy_parse(parser, lexer);

    program = parse_source("int32 main() { global::foo; return 0; }", &parser, &lexer);
    CHECK(program != NULL && parser && parser->error_count == 0, "global short errors=%d",
          parser ? parser->error_count : -1);
    ident = find_node(program, AST_IDENTIFIER);
    CHECK(ident && ident->data.identifier_name && strcmp(ident->data.identifier_name, "global::foo") == 0,
          "global short name");
    destroy_parse(parser, lexer);
}

static void check_named_type_validation(void) {
    struct {
        const char* source;
        const char* name;
    } valid[] = {
        {"List<int32>", "List<int32>"},
        {"Dictionary<string, List<int32>>", "Dictionary<string,List<int32>>"},
        {"Outer.Inner<int32>", "Outer.Inner<int32>"},
        {"List<fn(int32)->int32>", "List<fn(int32)->int32>"},
        {"List<int32?>", "List<int32?>"},
        {"List<int32*>", "List<int32*>"},
        {"List<int32[]>", "List<int32[]>"},
        {"List<ref int32>", "List<refint32>"},
    };
    for (size_t i = 0; i < sizeof(valid) / sizeof(valid[0]); i++) {
        char source[256];
        snprintf(source, sizeof(source), "%s x;", valid[i].source);
        Lexer* lexer = lexer_create(source);
        Parser* parser = lexer ? parser_create(lexer) : NULL;
        KrtSourceType type = {0};
        bool ok = parser && KrtParseSourceType(parser, &type);
        CHECK(ok && parser->error_count == 0, "valid type=%s ok=%d errors=%d", valid[i].source, ok ? 1 : 0,
              parser ? parser->error_count : -1);
        CHECK(type.type_name && strcmp(type.type_name, valid[i].name) == 0, "valid type=%s name=%s", valid[i].source,
              type.type_name ? type.type_name : "(null)");
        CHECK(parser && parser->current_token.type == TOKEN_IDENTIFIER &&
                  strcmp(parser->current_token.value, "x") == 0,
              "valid type=%s trailing token", valid[i].source);
        destroy_parse(parser, lexer);
    }
    const char* invalid[] = {
        "List<>", "List<+>", "List<.>", "List<a.>", "List<int32,>", "List<,int32>", "List<}>", "List<;>",
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
        char source[256];
        snprintf(source, sizeof(source), "%s x;", invalid[i]);
        Lexer* lexer = lexer_create(source);
        Parser* parser = lexer ? parser_create(lexer) : NULL;
        KrtSourceType type = {0};
        bool ok = parser && KrtParseSourceType(parser, &type);
        CHECK(!ok && parser && parser->error_count > 0, "invalid type=%s accepted ok=%d errors=%d", invalid[i],
              ok ? 1 : 0, parser ? parser->error_count : -1);
        destroy_parse(parser, lexer);
    }
}

static void check_sizeof_delegate_return_type(void) {
    const char* bad[] = {
        "int32 main() { return sizeof(delegate 5(int32)); }",
        "int32 main() { return sizeof(delegate *(int32)); }",
        "int32 main() { return sizeof(delegate )(int32)); }",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        Parser* parser = NULL;
        Lexer* lexer = NULL;
        ASTNode* program = parse_source(bad[i], &parser, &lexer);
        CHECK(program != NULL && parser && parser->error_count > 0, "bad delegate source=%s errors=%d", bad[i],
              parser ? parser->error_count : -1);
        CHECK(find_node(program, AST_DELEGATE_TYPE) == NULL, "bad delegate source=%s produced node", bad[i]);
        destroy_parse(parser, lexer);
    }
    Parser* parser = NULL;
    Lexer* lexer = NULL;
    ASTNode* program = parse_source("int32 main() { return sizeof(delegate int32(int32)); }", &parser, &lexer);
    CHECK(program != NULL && parser && parser->error_count == 0, "delegate valid errors=%d",
          parser ? parser->error_count : -1);
    ASTNode* delegate = find_node(program, AST_DELEGATE_TYPE);
    CHECK(delegate && delegate->data.delegate_decl.return_type == TOKEN_INT32 &&
              delegate->data.delegate_decl.parameter_count == 1,
          "delegate valid node");
    destroy_parse(parser, lexer);

    program = parse_source("int32 main() { return sizeof(delegate Foo(int32, string)); }", &parser, &lexer);
    CHECK(program != NULL && parser && parser->error_count == 0, "delegate named errors=%d",
          parser ? parser->error_count : -1);
    delegate = find_node(program, AST_DELEGATE_TYPE);
    CHECK(delegate && delegate->data.delegate_decl.return_type == TOKEN_IDENTIFIER &&
              delegate->data.delegate_decl.parameter_count == 2,
          "delegate named node");
    destroy_parse(parser, lexer);
}

static void check_static_variable_clone_template_type(void) {
    Parser* parser = NULL;
    Lexer* lexer = NULL;
    ASTNode* program = parse_source("static Box<int32> value;", &parser, &lexer);
    CHECK(program != NULL && parser && parser->error_count == 0, "static generic errors=%d",
          parser ? parser->error_count : -1);
    ASTNode* decl = find_node(program, AST_STATIC_VARIABLE_DECLARATION);
    CHECK(decl && decl->data.static_variable_decl.template_instantiation_type &&
              strcmp(decl->data.static_variable_decl.template_instantiation_type, "Box<int32>") == 0,
          "static generic original type");
    KrtArena* clone_arena = KrtArenaCreateLocal(64 * 1024);
    ASTNode* clone = decl && clone_arena ? KrtAstClone(clone_arena, decl) : NULL;
    CHECK(clone && clone->type == AST_STATIC_VARIABLE_DECLARATION, "static clone failed");
    CHECK(clone && clone->data.static_variable_decl.template_instantiation_type &&
              strcmp(clone->data.static_variable_decl.template_instantiation_type, "Box<int32>") == 0,
          "static clone type");
    CHECK(clone && decl &&
              clone->data.static_variable_decl.template_instantiation_type !=
                  decl->data.static_variable_decl.template_instantiation_type,
          "static clone shares original string");
    destroy_parse(parser, lexer);
    CHECK(clone && clone->data.static_variable_decl.template_instantiation_type &&
              strcmp(clone->data.static_variable_decl.template_instantiation_type, "Box<int32>") == 0,
          "static clone type after original arena destroyed");
    if (clone_arena) {
        KrtArenaDestroy(clone_arena);
    }
}

int main(void) {
    check_error_report_note_count();
    check_error_report_source_self_assignment();
    check_parser_zero_arena();
    check_top_level_unexpected_token();
    check_duplicate_default();
    check_for_increment_failure();
    check_foreach_type_declarations();
    check_print_has_newline();
    check_return_expression_failure();
    check_unsafe_block_failure();
    check_array_cast_lookahead();
    check_ast_visit_null_visitor();
    check_call_position();
    check_duplicate_diagnostics();
    check_global_scope_long_identifier();
    check_named_type_validation();
    check_sizeof_delegate_return_type();
    check_static_variable_clone_template_type();
    return failures ? 1 : 0;
}
'''


def no_core():
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))


class FrontendW3Regressions(unittest.TestCase):
    def run_harness(self, source, sources):
        compiler = os.environ.get("CC", "cc")
        with tempfile.TemporaryDirectory(prefix="kairote-w3-harness-") as directory:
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
        with tempfile.TemporaryDirectory(prefix="kairote-w3-") as directory:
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

    def test_lexer_w3_regressions(self):
        self.run_harness(LEXER_HARNESS, LEXER_SOURCES)

    def test_parser_w3_regressions(self):
        self.run_harness(PARSER_HARNESS, PARSER_SOURCES)

    def test_lexer_struct_has_no_current_token_field(self):
        header = (ROOT / "Re.KrtC/src/Compiler/Frontend/Lexer/Tokenizer.h").read_text()
        start = header.index("typedef struct {", header.index("} Token;"))
        end = header.index("} Lexer;", start)
        self.assertNotIn("current_token", header[start:end])

    def test_foreach_type_declarations_compile_and_run(self):
        self.check_program("""
int32 main() {
    int32[] values = new int32[3];
    values[0] = 1;
    values[1] = 2;
    values[2] = 3;
    int32 sum = 0;
    foreach (var value in values) { sum += value; }
    foreach (int32 value in values) { sum += value; }
    return sum == 12 ? 0 : 1;
}
""")

    def test_duplicate_default_diagnostic(self):
        self.check_program("int32 main() { switch (1) { default: return 1; default: return 2; } return 0; }",
                           error="duplicate 'default' clause in switch", run=False)

    def test_duplicate_diagnostics_are_single(self):
        cases = [
            ("int32 main() { f(x: ); return 0; }", "malformed call argument list", None),
            ("int32 main() { f(1 + ); return 0; }", "Expected right operand of binary operator",
             "malformed call argument list"),
            ("int32 main() { 1 + ; return 0; }", "Expected right operand of binary operator", None),
            ("int32 main() { stackalloc int32[1 + ]; return 0; }", "Expected right operand of binary operator",
             "expected stackalloc"),
            ("int32 main() { [1, ]; return 0; }", "expected an expression", "malformed array literal"),
            ("int32 main() { new Foo[]; return 0; }", "expected an expression", "expected ']' after array size"),
            ("int32 main() { new Foo(1 + ); return 0; }", "Expected right operand of binary operator",
             "expected constructor argument"),
            ("int32 main() { new int32[]; return 0; }", "expected an expression", "expected array size expression"),
        ]
        for source, diagnostic, absent in cases:
            with self.subTest(source=source):
                if not COMPILER.is_file():
                    self.skipTest(f"KrtC compiler not found at {COMPILER}")
                with tempfile.TemporaryDirectory(prefix="kairote-w3-diag-") as directory:
                    work = Path(directory)
                    libs = work / "libs"
                    if not libs.exists() and (ROOT / "libs").is_dir():
                        libs.symlink_to(ROOT / "libs")
                    source_path = work / "Main.krt"
                    source_path.write_text(source)
                    result = subprocess.run([str(COMPILER), str(source_path), "output", str(work / "Main")],
                                            cwd=work, capture_output=True, text=True, timeout=60)
                    output = result.stdout + result.stderr
                    self.assertNotEqual(result.returncode, 0, output + source)
                    self.assertEqual(output.count(diagnostic), 1, output + source)
                    if absent is not None:
                        self.assertNotIn(absent, output, output + source)

    def test_sizeof_delegate_return_type_diagnostic(self):
        self.check_program("int32 main() { return sizeof(delegate 5(int32)); }",
                           error="expected delegate return type", run=False)

    def test_named_type_invalid_generic_diagnostic(self):
        self.check_program("int32 main() { List<+> x; return 0; }",
                           error="Invalid or excessively nested generic type name", run=False)


if __name__ == "__main__":
    unittest.main()
