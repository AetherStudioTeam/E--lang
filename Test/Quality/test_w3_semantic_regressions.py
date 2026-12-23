"""Regression tests for W3 semantic analyzer and semantic support fixes."""
import os
from pathlib import Path
import resource
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
COMPILER = Path(os.environ.get("KRTC", ROOT / "Re.KrtC/build/KrtC")).resolve()
SEMANTIC_SOURCES = (
    "Re.KrtC/src/Compiler/Frontend/Semantic/SemanticAnalyzer.c",
    "Re.KrtC/src/Compiler/Frontend/Semantic/SymbolTable.c",
    "Re.KrtC/src/Compiler/Frontend/Semantic/Generics.c",
    "Re.KrtC/src/Compiler/Frontend/Semantic/NameMangling.c",
    "Re.KrtC/src/Compiler/Frontend/CompilerError.c",
    "Re.KrtC/src/Compiler/Frontend/Parser/Ast.c",
    "Re.KrtC/src/Compiler/Frontend/Parser/ParserBase.c",
    "Re.KrtC/src/Compiler/Frontend/Parser/ParserExpression.c",
    "Re.KrtC/src/Compiler/Frontend/Parser/ParserStatement.c",
    "Re.KrtC/src/Compiler/Frontend/Parser/ParserAdvanced.c",
    "Re.KrtC/src/Compiler/Frontend/Parser/Parser.c",
    "Re.KrtC/src/Compiler/Frontend/Lexer/Tokenizer.c",
    "Re.KrtC/src/Accelerator.c",
    "Re.KrtC/src/Core/Memory/Arena.c",
)

SEMANTIC_HARNESS = r'''#include "Compiler/Frontend/Semantic/SemanticAnalyzer.h"
#include "Compiler/Frontend/Semantic/SymbolTable.h"
#include "Compiler/Frontend/Parser/Parser.h"
#include "Compiler/Frontend/Lexer/Tokenizer.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

KrtTokenType KrtTokenFromTypeName(const char* name);
bool semantic_analyzer_analyze_static_variable_decl(SemanticAnalyzer* analyzer, ASTNode* var_decl);

static int fail_at = -1;
static int alloc_count = 0;

static int should_fail(void) {
    alloc_count++;
    return fail_at >= 0 && alloc_count == fail_at;
}

void* KrtSafeMalloc(size_t size, const char* file, int line) {
    (void)file;
    (void)line;
    if (should_fail()) {
        return NULL;
    }
    return malloc(size ? size : 1);
}

void* KrtSafeCalloc(size_t count, size_t size, const char* file, int line) {
    (void)file;
    (void)line;
    if (should_fail()) {
        return NULL;
    }
    return calloc(count ? count : 1, size ? size : 1);
}

void* KrtSafeRealloc(void* ptr, size_t size, const char* file, int line) {
    (void)file;
    (void)line;
    if (should_fail()) {
        return NULL;
    }
    return realloc(ptr, size ? size : 1);
}

char* KrtSafeStrdup(const char* str, const char* file, int line) {
    (void)file;
    (void)line;
    if (should_fail() || !str) {
        return NULL;
    }
    size_t length = strlen(str) + 1;
    char* copy = (char*)malloc(length);
    if (copy) {
        memcpy(copy, str, length);
    }
    return copy;
}

void KrtSafeFree(void* ptr, const char* file, int line) {
    (void)file;
    (void)line;
    free(ptr);
}

void KrtMemoryReportError(const char* error_type, const void* ptr, const char* file, int line, const char* format, ...) {
    (void)error_type;
    (void)ptr;
    (void)file;
    (void)line;
    (void)format;
}

ASTNode* KrtStdlibCacheClone(const char* path, KrtArena* arena, bool expand_macros) {
    (void)path;
    (void)arena;
    (void)expand_macros;
    return NULL;
}

const char* KrtStdlibCacheLastError(void) {
    return NULL;
}

bool KrtCompilePipelineAddImportedFile(void* pipeline, const char* file_path) {
    (void)pipeline;
    (void)file_path;
    return false;
}

static int failures;
#define CHECK(cond, ...)                                                                                               \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            fprintf(stderr, __VA_ARGS__);                                                                              \
            fprintf(stderr, "\n");                                                                                     \
            failures++;                                                                                                \
        }                                                                                                              \
    } while (0)

static bool report_has(SemanticAnalyzer* analyzer, const char* needle) {
    if (!analyzer || !analyzer->error_report) {
        return false;
    }
    for (int i = 0; i < analyzer->error_report->error_count; i++) {
        if (strstr(analyzer->error_report->errors[i].message, needle)) {
            return true;
        }
    }
    return false;
}

static void reset_errors(SemanticAnalyzer* analyzer) {
    analyzer->error_count = 0;
    if (analyzer->error_report) {
        analyzer->error_report->error_count = 0;
        analyzer->error_report->warning_count = 0;
    }
}

typedef struct {
    Lexer* lexer;
    Parser* parser;
    ASTNode* ast;
} Parsed;

static Parsed parse_source(const char* source) {
    Parsed parsed = {0};
    parsed.lexer = lexer_create(source);
    parsed.parser = parsed.lexer ? parser_create(parsed.lexer) : NULL;
    parsed.ast = parsed.parser ? parser_parse(parsed.parser) : NULL;
    return parsed;
}

static void parsed_destroy(Parsed parsed) {
    if (parsed.parser) {
        parser_destroy(parsed.parser);
    }
    if (parsed.lexer) {
        lexer_destroy(parsed.lexer);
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

static void check_ast_clone(void) {
    KrtArena* arena = KrtArenaCreateLocal(KRT_ARENA_DEFAULT_BLOCK_SIZE);
    CHECK(arena != NULL, "arena create failed");
    if (!arena) {
        return;
    }
    ASTNode call;
    memset(&call, 0, sizeof(call));
    call.type = AST_CALL;
    call.data.call.name = "foo";
    call.data.call.is_global_scope = 1;
    ASTNode* clone = KrtAstClone(arena, &call);
    CHECK(clone && clone->data.call.name && strcmp(clone->data.call.name, "global::foo") == 0,
          "global clone name=%s", clone && clone->data.call.name ? clone->data.call.name : "(null)");
    CHECK(clone && clone->data.call.is_global_scope == 1, "global clone flag lost");
    ASTNode* clone2 = clone ? KrtAstClone(arena, clone) : NULL;
    CHECK(clone2 && clone2->data.call.name && strcmp(clone2->data.call.name, "global::foo") == 0,
          "double clone name=%s", clone2 && clone2->data.call.name ? clone2->data.call.name : "(null)");
    ASTNode plain;
    memset(&plain, 0, sizeof(plain));
    plain.type = AST_CALL;
    plain.data.call.name = "bar";
    ASTNode* plain_clone = KrtAstClone(arena, &plain);
    CHECK(plain_clone && plain_clone->data.call.name && strcmp(plain_clone->data.call.name, "bar") == 0,
          "plain clone name=%s", plain_clone && plain_clone->data.call.name ? plain_clone->data.call.name : "(null)");
    ASTNode prefixed;
    memset(&prefixed, 0, sizeof(prefixed));
    prefixed.type = AST_CALL;
    prefixed.data.call.name = "global::baz";
    prefixed.data.call.is_global_scope = 1;
    ASTNode* prefixed_clone = KrtAstClone(arena, &prefixed);
    CHECK(prefixed_clone && prefixed_clone->data.call.name &&
              strcmp(prefixed_clone->data.call.name, "global::baz") == 0,
          "prefixed clone name=%s",
          prefixed_clone && prefixed_clone->data.call.name ? prefixed_clone->data.call.name : "(null)");
    KrtArenaDestroy(arena);
}

static void check_using_directive(void) {
    SemanticAnalyzer* analyzer = semantic_analyzer_create();
    CHECK(analyzer != NULL, "analyzer create failed");
    if (!analyzer) {
        return;
    }
    ASTNode node;
    memset(&node, 0, sizeof(node));
    node.type = AST_USING_DIRECTIVE;
    node.data.using_directive.path_length = 1;
    node.data.using_directive.namespace_path = NULL;
    semantic_analyzer_analyze_statement(analyzer, &node);
    CHECK(analyzer->error_count == 1, "malformed using errors=%d", analyzer->error_count);
    CHECK(report_has(analyzer, "Using directive is missing its namespace path"), "malformed using message missing");
    reset_errors(analyzer);

    char* parts[] = {"Foo", NULL};
    memset(&node, 0, sizeof(node));
    node.type = AST_USING_DIRECTIVE;
    node.data.using_directive.path_length = 2;
    node.data.using_directive.namespace_path = parts;
    semantic_analyzer_analyze_statement(analyzer, &node);
    CHECK(analyzer->error_count == 1, "empty using part errors=%d", analyzer->error_count);
    CHECK(report_has(analyzer, "Using directive has an empty namespace part"), "empty using part message missing");
    reset_errors(analyzer);

    UsingDirective* existing = (UsingDirective*)KRT_CALLOC(1, sizeof(*existing));
    CHECK(existing != NULL, "existing directive alloc failed");
    if (existing) {
        existing->path_length = 1;
        existing->namespace_path = NULL;
        analyzer->using_directives[analyzer->using_count++] = existing;
    }
    char* valid_parts[] = {"Foo"};
    memset(&node, 0, sizeof(node));
    node.type = AST_USING_DIRECTIVE;
    node.data.using_directive.path_length = 1;
    node.data.using_directive.namespace_path = valid_parts;
    semantic_analyzer_analyze_statement(analyzer, &node);
    CHECK(analyzer->error_count == 0, "valid using after null existing errors=%d", analyzer->error_count);
    CHECK(analyzer->using_count == 2, "using_count=%d", analyzer->using_count);
    semantic_analyzer_destroy(analyzer);
}

static bool validate_one(SemanticAnalyzer* analyzer, const char* constraint_type, const char* type_arg) {
    ASTNode decl;
    memset(&decl, 0, sizeof(decl));
    decl.type = AST_CLASS_DECLARATION;
    char* params[] = {"T"};
    decl.data.class_decl.template_params = params;
    decl.data.class_decl.template_param_count = 1;
    ASTNode constraint;
    memset(&constraint, 0, sizeof(constraint));
    constraint.type = AST_GENERIC_CONSTRAINT;
    constraint.data.generic_constraint.param_name = "T";
    constraint.data.generic_constraint.constraint_type = (char*)constraint_type;
    ASTNode* constraints[] = {&constraint};
    decl.data.class_decl.constraints = constraints;
    decl.data.class_decl.constraint_count = 1;
    const char* args[] = {type_arg};
    return semantic_analyzer_validate_constraints(analyzer, &decl, args, 1);
}

static void check_constraints(void) {
    const char* source = "interface IDisposable { }\n"
                         "class Empty { public int32 n; }\n"
                         "class WithCtor { public WithCtor() { } }\n"
                         "class OnlyArg { public int32 OnlyArg(int32 n) { return n; } }\n"
                         "class Good : IDisposable { }\n"
                         "class Bad { }\n";
    Parsed parsed = parse_source(source);
    CHECK(parsed.ast != NULL, "constraint source parse failed");
    SemanticAnalyzer* analyzer = semantic_analyzer_create();
    CHECK(analyzer != NULL, "analyzer create failed");
    if (parsed.ast && analyzer) {
        analyzer->require_entry_point = false;
        SemanticAnalysisResult* result = semantic_analyzer_analyze(analyzer, parsed.ast);
        CHECK(result && result->success, "constraint source analyze failed errors=%d", analyzer->error_count);
        reset_errors(analyzer);
        CHECK(!validate_one(analyzer, "class", "int32"), "class constraint accepted int32");
        reset_errors(analyzer);
        CHECK(!validate_one(analyzer, "class", "int2"), "class constraint accepted int2");
        reset_errors(analyzer);
        CHECK(!validate_one(analyzer, "class", "uint128"), "class constraint accepted uint128");
        reset_errors(analyzer);
        CHECK(!validate_one(analyzer, "class", "float64"), "class constraint accepted float64");
        reset_errors(analyzer);
        CHECK(!validate_one(analyzer, "class", "bool"), "class constraint accepted bool");
        reset_errors(analyzer);
        CHECK(!validate_one(analyzer, "class", "char"), "class constraint accepted char");
        reset_errors(analyzer);
        CHECK(validate_one(analyzer, "class", "string"), "class constraint rejected string");
        reset_errors(analyzer);
        CHECK(validate_one(analyzer, "class", "Empty"), "class constraint rejected class");
        reset_errors(analyzer);
        CHECK(validate_one(analyzer, "struct", "int32"), "struct constraint rejected int32");
        reset_errors(analyzer);
        CHECK(validate_one(analyzer, "struct", "int2"), "struct constraint rejected int2");
        reset_errors(analyzer);
        CHECK(validate_one(analyzer, "struct", "uint128"), "struct constraint rejected uint128");
        reset_errors(analyzer);
        CHECK(validate_one(analyzer, "struct", "float64"), "struct constraint rejected float64");
        reset_errors(analyzer);
        CHECK(validate_one(analyzer, "struct", "bool"), "struct constraint rejected bool");
        reset_errors(analyzer);
        CHECK(validate_one(analyzer, "struct", "char"), "struct constraint rejected char");
        reset_errors(analyzer);
        CHECK(!validate_one(analyzer, "struct", "string"), "struct constraint accepted string");
        reset_errors(analyzer);
        CHECK(!validate_one(analyzer, "struct", "Empty"), "struct constraint accepted class");
        reset_errors(analyzer);
        CHECK(validate_one(analyzer, "new()", "int32"), "new() rejected value type");
        reset_errors(analyzer);
        CHECK(validate_one(analyzer, "new()", "object"), "new() rejected object");
        reset_errors(analyzer);
        CHECK(validate_one(analyzer, "new()", "Empty"), "new() rejected implicit default ctor");
        reset_errors(analyzer);
        CHECK(validate_one(analyzer, "new()", "WithCtor"), "new() rejected explicit default ctor");
        reset_errors(analyzer);
        CHECK(!validate_one(analyzer, "new()", "OnlyArg"), "new() accepted arg-only ctor");
        reset_errors(analyzer);
        CHECK(!validate_one(analyzer, "new()", "NoSuch"), "new() accepted unknown class");
        reset_errors(analyzer);
        CHECK(validate_one(analyzer, "IDisposable", "Good"), "IDisposable rejected implementer");
        reset_errors(analyzer);
        CHECK(!validate_one(analyzer, "IDisposable", "Bad"), "IDisposable accepted non-implementer");
        reset_errors(analyzer);
        CHECK(!validate_one(analyzer, "IDisposable", "int32"), "IDisposable accepted int32");
        reset_errors(analyzer);
        CHECK(!validate_one(analyzer, "IDisposable", "string"), "IDisposable accepted string");
        reset_errors(analyzer);
    }
    semantic_analyzer_destroy(analyzer);
    parsed_destroy(parsed);
}

static void check_error_report_baseline(void) {
    Parsed bad = parse_source("int32 bad(){ return missing; }");
    Parsed good = parse_source("int32 good(){ return 1; }");
    CHECK(bad.ast && good.ast, "error report parse failed");
    SemanticAnalyzer* analyzer = semantic_analyzer_create();
    CHECK(analyzer != NULL, "analyzer create failed");
    if (bad.ast && good.ast && analyzer) {
        analyzer->require_entry_point = false;
        SemanticAnalysisResult* first = semantic_analyzer_analyze(analyzer, bad.ast);
        CHECK(first && !first->success && first->error_count == 1, "first result success=%d errors=%d",
              first ? first->success : -1, first ? first->error_count : -1);
        CHECK(analyzer->error_report && analyzer->error_report->error_count == 1, "first report errors=%d",
              analyzer->error_report ? analyzer->error_report->error_count : -1);
        CHECK(report_has(analyzer, "Undefined identifier: missing"), "first report message missing");
        SemanticAnalysisResult* second = semantic_analyzer_analyze(analyzer, good.ast);
        CHECK(second && second->success && second->error_count == 0, "second result success=%d errors=%d",
              second ? second->success : -1, second ? second->error_count : -1);
        CHECK(analyzer->error_report && analyzer->error_report->error_count == 0, "second report errors=%d",
              analyzer->error_report ? analyzer->error_report->error_count : -1);
        CHECK(second && second->error_report == analyzer->error_report, "result report not borrowed");
    }
    semantic_analyzer_destroy(analyzer);
    parsed_destroy(bad);
    parsed_destroy(good);

    Parsed warn1 = parse_source("int32 warn_one(){ return 1; }");
    Parsed warn2 = parse_source("int32 warn_two(){ return 2; }");
    CHECK(warn1.ast && warn2.ast, "warning parse failed");
    SemanticAnalyzer* warning_analyzer = semantic_analyzer_create();
    CHECK(warning_analyzer != NULL, "warning analyzer create failed");
    if (warn1.ast && warn2.ast && warning_analyzer) {
        SemanticAnalysisResult* first = semantic_analyzer_analyze(warning_analyzer, warn1.ast);
        CHECK(first && first->warning_count == 1, "first warning_count=%d", first ? first->warning_count : -1);
        SemanticAnalysisResult* second = semantic_analyzer_analyze(warning_analyzer, warn2.ast);
        CHECK(second && second->warning_count == 1, "second warning_count=%d", second ? second->warning_count : -1);
        CHECK(warning_analyzer->error_report && warning_analyzer->error_report->warning_count == 1,
              "report warning_count=%d",
              warning_analyzer->error_report ? warning_analyzer->error_report->warning_count : -1);
    }
    semantic_analyzer_destroy(warning_analyzer);
    parsed_destroy(warn1);
    parsed_destroy(warn2);
}

static void check_unterminated_template_and_rollback(void) {
    SemanticAnalyzer* analyzer = semantic_analyzer_create();
    CHECK(analyzer != NULL, "analyzer create failed");
    if (!analyzer) {
        return;
    }
    ASTNode decl;
    memset(&decl, 0, sizeof(decl));
    decl.type = AST_VARIABLE_DECLARATION;
    decl.data.variable_decl.name = "x";
    decl.data.variable_decl.type = TOKEN_IDENTIFIER;
    decl.data.variable_decl.template_instantiation_type = "Box<int32";
    decl.declared_type.token = TOKEN_IDENTIFIER;
    decl.declared_type.type_name = "Box<int32";
    bool ok = semantic_analyzer_analyze_variable_decl(analyzer, &decl);
    CHECK(!ok, "unterminated template accepted");
    CHECK(report_has(analyzer, "Unterminated template instantiation: Box<int32"),
          "unterminated template message missing");
    CHECK(symbol_table_lookup_current_scope(analyzer->symbol_table, "x") == NULL,
          "unterminated template left symbol");
    reset_errors(analyzer);

    memset(&decl, 0, sizeof(decl));
    decl.type = AST_VARIABLE_DECLARATION;
    decl.data.variable_decl.name = "y";
    decl.data.variable_decl.type = TOKEN_IDENTIFIER;
    decl.declared_type.token = TOKEN_IDENTIFIER;
    decl.declared_type.type_name = "NoSuchType";
    ok = semantic_analyzer_analyze_variable_decl(analyzer, &decl);
    CHECK(!ok, "undefined type accepted");
    CHECK(report_has(analyzer, "Undefined type: NoSuchType"), "undefined type message missing");
    CHECK(symbol_table_lookup_current_scope(analyzer->symbol_table, "y") == NULL,
          "failed variable decl left symbol");
    reset_errors(analyzer);

    ASTNode bad_value;
    memset(&bad_value, 0, sizeof(bad_value));
    bad_value.type = AST_STRING;
    bad_value.data.string_value = "bad";
    memset(&decl, 0, sizeof(decl));
    decl.type = AST_STATIC_VARIABLE_DECLARATION;
    decl.data.static_variable_decl.name = "s";
    decl.data.static_variable_decl.type = TOKEN_INT32;
    decl.data.static_variable_decl.value = &bad_value;
    decl.declared_type.token = TOKEN_INT32;
    ok = semantic_analyzer_analyze_static_variable_decl(analyzer, &decl);
    CHECK(!ok, "static bad initializer accepted");
    CHECK(symbol_table_lookup_current_scope(analyzer->symbol_table, "s") == NULL,
          "failed static decl left symbol");
    reset_errors(analyzer);
    semantic_analyzer_destroy(analyzer);
}

static void check_throw_validation(void) {
    SemanticAnalyzer* analyzer = semantic_analyzer_create();
    CHECK(analyzer != NULL, "analyzer create failed");
    if (!analyzer) {
        return;
    }
    ASTNode thr;
    memset(&thr, 0, sizeof(thr));
    thr.type = AST_THROW_STATEMENT;
    bool ok = semantic_analyzer_analyze_statement(analyzer, &thr);
    CHECK(!ok && report_has(analyzer, "Rethrow is only valid inside a catch block"), "bare rethrow accepted");
    reset_errors(analyzer);
    analyzer->catch_depth = 1;
    ok = semantic_analyzer_analyze_statement(analyzer, &thr);
    CHECK(ok, "rethrow inside catch rejected");
    analyzer->catch_depth = 0;
    reset_errors(analyzer);

    SymbolEntry* sym = symbol_table_define(analyzer->symbol_table, "x", SYMBOL_VARIABLE, 0, NULL);
    CHECK(sym != NULL, "define x failed");
    if (sym) {
        sym->source_type = (KrtSourceType){.token = TOKEN_IDENTIFIER, .type_name = "NoSuch"};
        sym->value_type = TOKEN_IDENTIFIER;
        sym->is_initialized = 1;
    }
    ASTNode id;
    memset(&id, 0, sizeof(id));
    id.type = AST_IDENTIFIER;
    id.data.identifier_name = "x";
    memset(&thr, 0, sizeof(thr));
    thr.type = AST_THROW_STATEMENT;
    thr.data.throw_stmt.exception_expr = &id;
    ok = semantic_analyzer_analyze_statement(analyzer, &thr);
    CHECK(!ok && report_has(analyzer, "Unknown exception type: NoSuch"), "unknown throw type accepted");
    reset_errors(analyzer);
    semantic_analyzer_destroy(analyzer);
}

static void declare_duplicate_cb(void* context) {
    symbol_table_declare((SymbolTable*)context, "dup", SYMBOL_VARIABLE, 12);
}

static void define_duplicate_cb(void* context) {
    symbol_table_define((SymbolTable*)context, "def", SYMBOL_VARIABLE, 9, NULL);
}

static void check_undefined_cb(void* context) {
    symbol_table_check_undefined((SymbolTable*)context);
}

static void declare_null_scope_cb(void* context) {
    symbol_table_declare((SymbolTable*)context, "nullsym", SYMBOL_VARIABLE, 1);
}

static bool push_scope_result;
static void push_scope_cb(void* context) {
    push_scope_result = symbol_table_push_scope((SymbolTable*)context);
}

static void check_symbol_table(void) {
    char output[2048];
    SymbolTable* table = symbol_table_create();
    CHECK(table != NULL, "symbol table create failed");
    if (table) {
        CHECK(symbol_table_declare(table, "dup", SYMBOL_VARIABLE, 5) != NULL, "declare dup failed");
        CHECK(symbol_table_define(table, "dup", SYMBOL_VARIABLE, 6, NULL) != NULL, "define dup failed");
        capture_stderr(declare_duplicate_cb, table, output, sizeof(output));
        CHECK(strstr(output, "符号表错误: 第 12 行: 符号 'dup' 重复声明") != NULL, "duplicate message=%s", output);
        CHECK(strstr(output, "already defined") == NULL, "english duplicate message=%s", output);
        symbol_table_destroy(table);
    }

    table = symbol_table_create();
    CHECK(table != NULL, "symbol table create failed");
    if (table) {
        CHECK(symbol_table_declare(table, "def", SYMBOL_VARIABLE, 3) != NULL, "declare def failed");
        CHECK(symbol_table_define(table, "def", SYMBOL_VARIABLE, 4, NULL) != NULL, "define def failed");
        capture_stderr(define_duplicate_cb, table, output, sizeof(output));
        CHECK(strstr(output, "符号表错误: 第 9 行: 符号 'def' 在当前作用域已定义") != NULL, "define message=%s", output);
        symbol_table_destroy(table);
    }

    table = symbol_table_create();
    CHECK(table != NULL, "symbol table create failed");
    if (table) {
        CHECK(symbol_table_declare(table, "undef", SYMBOL_VARIABLE, 7) != NULL, "declare undef failed");
        capture_stderr(check_undefined_cb, table, output, sizeof(output));
        CHECK(strstr(output, "符号表错误: 第 7 行: 符号 'undef' 已声明但未定义") != NULL, "undefined message=%s", output);
        symbol_table_destroy(table);
    }

    table = symbol_table_create();
    CHECK(table != NULL, "symbol table create failed");
    if (table) {
        SymbolScope* saved = table->current_scope;
        table->current_scope = NULL;
        capture_stderr(declare_null_scope_cb, table, output, sizeof(output));
        CHECK(strstr(output, "符号表没有活动作用域") != NULL, "null scope message=%s", output);
        CHECK(table->error_count == 1, "null scope errors=%d", table->error_count);
        capture_stderr(push_scope_cb, table, output, sizeof(output));
        CHECK(!push_scope_result, "push_scope with null current accepted");
        CHECK(table->error_count == 2, "null scope push errors=%d", table->error_count);
        table->current_scope = saved;
        symbol_table_destroy(table);
    }

    SymbolTable* grow = symbol_table_create();
    CHECK(grow != NULL, "grow table create failed");
    if (grow) {
        CHECK(symbol_table_declare(grow, "dup", SYMBOL_VARIABLE, 1) != NULL, "grow declare dup failed");
        SymbolEntry* older = symbol_table_lookup_current_scope(grow, "dup");
        SymbolEntry* newer = (SymbolEntry*)KRT_CALLOC(1, sizeof(*newer));
        CHECK(newer != NULL, "newer alloc failed");
        if (newer) {
            newer->name = KRT_STRDUP("dup");
            newer->type = SYMBOL_VARIABLE;
            newer->state = SYMBOL_DECLARED;
            newer->scope_next = grow->current_scope->symbols;
            grow->current_scope->symbols = newer;
            grow->current_scope->symbol_count++;
        }
        for (int i = 0; i < 20; i++) {
            char name[32];
            snprintf(name, sizeof(name), "sym%d", i);
            CHECK(symbol_table_declare(grow, name, SYMBOL_VARIABLE, i + 2) != NULL, "grow declare %s failed", name);
        }
        CHECK(newer && older != newer && symbol_table_lookup_current_scope(grow, "dup") == newer,
              "grow scope order lost newest symbol");
        symbol_table_destroy(grow);
    }

    SymbolTable* remove_table = symbol_table_create();
    CHECK(remove_table != NULL, "remove table create failed");
    if (remove_table) {
        SymbolEntry* r = symbol_table_declare(remove_table, "r", SYMBOL_VARIABLE, 1);
        CHECK(r != NULL, "declare r failed");
        KrtSymbolTableRemoveDeclared(remove_table, r);
        CHECK(symbol_table_lookup_current_scope(remove_table, "r") == NULL, "remove left symbol");
        CHECK(remove_table->symbol_count == 0, "remove symbol_count=%d", remove_table->symbol_count);
        CHECK(symbol_table_declare(remove_table, "r", SYMBOL_VARIABLE, 2) != NULL, "redeclare after remove failed");
        symbol_table_destroy(remove_table);
    }
}

static void check_token_from_type_name(void) {
    CHECK(KrtTokenFromTypeName("int2") == TOKEN_INT2, "int2 token=%d", (int)KrtTokenFromTypeName("int2"));
    CHECK(KrtTokenFromTypeName("uint128") == TOKEN_UINT128, "uint128 token=%d",
          (int)KrtTokenFromTypeName("uint128"));
    CHECK(KrtTokenFromTypeName("int30") == TOKEN_INT30, "int30 token=%d", (int)KrtTokenFromTypeName("int30"));
    CHECK(KrtTokenFromTypeName("int32") == TOKEN_INT32, "int32 token=%d", (int)KrtTokenFromTypeName("int32"));
    CHECK(KrtTokenFromTypeName("NoSuch") == TOKEN_EOF, "NoSuch token=%d", (int)KrtTokenFromTypeName("NoSuch"));
    CHECK(KrtTokenFromTypeName(NULL) == TOKEN_EOF, "NULL token=%d", (int)KrtTokenFromTypeName(NULL));
}


static void check_push_scope_oom(void) {
    SymbolTable* table = symbol_table_create();
    CHECK(table != NULL, "symbol table create failed");
    if (!table) {
        return;
    }
    SymbolScope* original = table->current_scope;
    char output[1024];
    alloc_count = 0;
    fail_at = 1;
    capture_stderr(push_scope_cb, table, output, sizeof(output));
    bool ok = push_scope_result;
    CHECK(!ok, "push_scope accepted OOM");
    CHECK(table->error_count == 1, "push_scope OOM errors=%d", table->error_count);
    CHECK(table->current_scope == original, "push_scope OOM changed current scope");
    fail_at = -1;
    ok = symbol_table_push_scope(table);
    CHECK(ok, "push_scope failed after OOM cleared");
    CHECK(table->current_scope && table->current_scope->scope_level == 1, "push_scope level=%d",
          table->current_scope ? table->current_scope->scope_level : -1);
    symbol_table_pop_scope(table);
    CHECK(table->current_scope == original, "pop_scope did not restore original scope");
    symbol_table_destroy(table);
}

static void check_generic_fallback_oom(void) {
    for (int offset = 1; offset <= 4; offset++) {
        SemanticAnalyzer* analyzer = semantic_analyzer_create();
        CHECK(analyzer != NULL, "analyzer create failed offset=%d", offset);
        if (!analyzer) {
            continue;
        }
        ASTNode decl;
        memset(&decl, 0, sizeof(decl));
        decl.type = AST_VARIABLE_DECLARATION;
        decl.data.variable_decl.name = "x";
        decl.data.variable_decl.type = TOKEN_IDENTIFIER;
        decl.data.variable_decl.template_instantiation_type = "Unknown<int32>";
        decl.declared_type.token = TOKEN_IDENTIFIER;
        decl.declared_type.type_name = "Unknown<int32>";
        alloc_count = 0;
        fail_at = offset;
        bool ok = semantic_analyzer_analyze_variable_decl(analyzer, &decl);
        CHECK(!ok, "generic fallback accepted OOM offset=%d", offset);
        CHECK(analyzer->error_count == 1, "generic fallback OOM offset=%d errors=%d", offset, analyzer->error_count);
        CHECK(report_has(analyzer, "Out of memory while parsing template"), "generic fallback OOM offset=%d message",
              offset);
        CHECK(symbol_table_lookup_current_scope(analyzer->symbol_table, "x") == NULL,
              "generic fallback OOM offset=%d left symbol", offset);
        CHECK(alloc_count == offset, "generic fallback OOM offset=%d alloc_count=%d", offset, alloc_count);
        fail_at = -1;
        semantic_analyzer_destroy(analyzer);
    }
}

int main(void) {
    check_ast_clone();
    check_using_directive();
    check_constraints();
    check_error_report_baseline();
    check_unterminated_template_and_rollback();
    check_throw_validation();
    check_symbol_table();
    check_token_from_type_name();
    check_push_scope_oom();
    check_generic_fallback_oom();
    return failures ? 1 : 0;
}
'''


def no_core():
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))


class W3SemanticRegressions(unittest.TestCase):
    def run_harness(self):
        compiler = os.environ.get("CC", "cc")
        with tempfile.TemporaryDirectory(prefix="kairote-w3-sem-") as directory:
            harness = Path(directory) / "Harness.c"
            binary = Path(directory) / "Harness"
            harness.write_text(SEMANTIC_HARNESS)
            command = [compiler, "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                       "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                       "-I" + str(ROOT / "Re.KrtC/src"), "-I" + str(ROOT / "Re.KrtC/Shared"),
                       str(harness), *[str(ROOT / path) for path in SEMANTIC_SOURCES],
                       "-lpthread", "-lm", "-o", str(binary)]
            try:
                build = subprocess.run(command, capture_output=True, text=True, timeout=120)
            except OSError as exc:
                self.skipTest(f"C compiler unavailable: {exc}")
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            environment = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:halt_on_error=1",
                               UBSAN_OPTIONS="halt_on_error=1")
            executed = subprocess.run([str(binary)], capture_output=True, text=True, timeout=60, env=environment)
            self.assertEqual(executed.returncode, 0, executed.stdout + executed.stderr)

    def test_semantic_support_and_symbol_table_harness(self):
        self.run_harness()

    def check_program(self, source, error=None, run=True, expected_exit=0, expected_stdout=None, extra_files=None,
                      forbidden=None):
        if not COMPILER.is_file():
            self.skipTest(f"KrtC compiler not found at {COMPILER}")
        with tempfile.TemporaryDirectory(prefix="kairote-w3-sem-") as directory:
            work = Path(directory)
            extra_files = extra_files or {}
            if not any(name.startswith("libs/") for name in extra_files) and (ROOT / "libs").is_dir():
                (work / "libs").symlink_to(ROOT / "libs")
            for relative, content in extra_files.items():
                target = work / relative
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_text(content)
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
                for text in forbidden or ():
                    self.assertNotIn(text, output, output + source)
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
            if expected_stdout is not None:
                self.assertIn(expected_stdout, executed.stdout)

    def run_multi(self, files):
        if not COMPILER.is_file():
            self.skipTest(f"KrtC compiler not found at {COMPILER}")
        with tempfile.TemporaryDirectory(prefix="kairote-w3-sem-multi-") as directory:
            work = Path(directory)
            if (ROOT / "libs").is_dir():
                (work / "libs").symlink_to(ROOT / "libs")
            names = []
            for name, content in files.items():
                (work / name).write_text(content)
                names.append(name)
            binary = work / "Main"
            result = subprocess.run([str(COMPILER), *names, "output", str(binary)], cwd=work,
                                    capture_output=True, text=True, timeout=60)
            output = result.stdout + result.stderr
            self.assertNotIn("[KrtMemoryError]", output, output)
            self.assertNotIn("AddressSanitizer", output, output)
            self.assertNotIn("runtime error:", output, output)
            return result.returncode, output

    def test_class_pointer_type_validation(self):
        self.check_program("""class Box<T> { public T value; }
class Foo { public int32 x; }
int main() {
    unsafe(using krt.mem;) {
        Box<int32>*? p = null;
        Foo f = new Foo();
        Foo*? q = &f;
        static Foo*? s = null;
        return 0;
    }
}
""")
        for source in (
            "int main(){ unsafe(using krt.mem;){ NoSuch*? p = null; return 0; } }\n",
            "int main(){ unsafe(using krt.mem;){ static NoSuch*? p = null; return 0; } }\n",
        ):
            with self.subTest(source=source):
                self.check_program(source, error="Undefined type: NoSuch", run=False)

    def test_variable_declaration_failure_rolls_back_symbol(self):
        cases = (
            ("int main(){ NoSuchType x; int32 x = 1; return x == 1 ? 0 : 1; }\n", "Undefined type: NoSuchType"),
            ("int main(){ int32 x = \"bad\"; int32 x = 1; return x == 1 ? 0 : 1; }\n",
             "Cannot convert between string and non-string values implicitly"),
            ("int main(){ unsafe(using krt.mem;){ int32* p; int32 p = 1; return p == 1 ? 0 : 1; } }\n",
             "Non-nullable pointer requires an initializer"),
            ("static int32 x = \"bad\";\nstatic int32 x = 1;\nint main(){ return x == 1 ? 0 : 1; }\n",
             "Cannot convert between string and non-string values implicitly"),
        )
        for source, diagnostic in cases:
            with self.subTest(source=source):
                self.check_program(source, error=diagnostic, run=False,
                                   forbidden=("already declared", "重复声明", "Failed to declare variable",
                                              "Failed to declare static variable"))

    def test_throw_and_rethrow_validation(self):
        cases = (
            ("int main(){ throw null; return 0; }\n", "Cannot throw null"),
            ("void f(){}\nint main(){ if (true) { throw f(); } return 0; }\n", "Cannot throw a void value"),
            ("int main(){ int32 x=1; unsafe(using krt.mem;){ int32* p=&x; if (x == 1) { throw p; } } return 0; }\n",
             "Cannot throw a pointer value"),
            ("int main(){ throw; return 0; }\n", "Rethrow is only valid inside a catch block"),
        )
        for source, diagnostic in cases:
            with self.subTest(source=source):
                self.check_program(source, error=diagnostic, run=False)
        self.check_program("""int32 main(){
    int32 n=1;
    try{
        try{throw 39;}catch(int32 x){throw;}finally{n+=2;}
    }catch(int32 value){n+=value;}
    if(n!=42){return 1;}
    return 0;
}
""")
        self.check_program("int main(){ try { throw 7; } catch (int32 e) { if (e != 7) return 1; } return 0; }\n")

    def test_wildcard_using_project_and_library(self):
        self.check_program("""using Foo.*;
namespace Foo { class Bar { public static int32 Value() { return 7; } } }
int32 main() { return Foo.Bar.Value() == 7 ? 0 : 1; }
""")
        self.check_program("""using Ext.*;
int32 main() { return A.Value() == 9 ? 0 : 1; }
""", extra_files={"libs/Ext/A.krt": "namespace Ext;\npublic static class A { public static int32 Value() { return 9; } }\n"})

    def test_char_bitwise_compound_assignment(self):
        self.check_program("int main(){ char c = 1; c &= 3; c |= 4; c ^= 1; c <<= 1; c >>= 1; return c == 4 ? 0 : 1; }\n")
        self.check_program("int main(){ bool b = true; b &= 1; return 0; }\n",
                           error="Bitwise compound assignment requires integer operands", run=False)
        self.check_program("int main(){ char c = 1; c &= 0.5; return 0; }\n",
                           error="Bitwise compound assignment requires integer operands", run=False)

    def test_nested_generic_namespace_canonicalization(self):
        self.check_program("""namespace Ns {
    class Bar<T> { public T value; }
    class Box<T> { public T value; }
    int32 Check() {
        Box<Bar<int32>> a = new Box<Bar<int32>>();
        a.value = new Bar<int32>();
        a.value.value = 7;
        Box<Ns.Bar<int32>> b = a;
        return b.value.value == 7 ? 0 : 1;
    }
}
int main(){ return Ns.Check(); }
""")

    def test_multi_file_error_report_isolated(self):
        returncode, output = self.run_multi({
            "A.krt": "int main(){ return missingA; }\n",
            "B.krt": "int32 helperB(){ return missingB; }\n",
        })
        self.assertNotEqual(returncode, 0, output)
        self.assertEqual(output.count("Undefined identifier: missingA"), 1, output)
        self.assertEqual(output.count("Undefined identifier: missingB"), 1, output)
        a_index = output.find("A.krt:1: Undefined identifier: missingA")
        b_index = output.find("B.krt:1: Undefined identifier: missingB")
        self.assertGreaterEqual(a_index, 0, output)
        self.assertGreaterEqual(b_index, 0, output)
        self.assertNotIn("missingB", output[a_index:b_index], output)
        self.assertNotIn("missingA", output[b_index:], output)
        returncode, output = self.run_multi({
            "A.krt": "int main(){ return missingA; }\n",
            "C.krt": "int32 helperC(){ return 1; }\n",
        })
        self.assertNotEqual(returncode, 0, output)
        self.assertEqual(output.count("Undefined identifier: missingA"), 1, output)
        self.assertNotIn("Failed to compile: C.krt", output)
        self.assertIn("1 of 2 files compiled", output)


if __name__ == "__main__":
    unittest.main()
