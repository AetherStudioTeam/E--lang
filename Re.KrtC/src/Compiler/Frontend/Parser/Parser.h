#ifndef KRT_PARSER_H
#define KRT_PARSER_H

#include "Core/Utils/Attributes.h"

#include "../Lexer/Tokenizer.h"
#include "Ast.h"

/** @brief Recursive-descent parser state for one lexer stream. */
typedef struct {
    /** Lexer supplying tokens; owned by the caller and must outlive the parser. */
    Lexer* lexer;
    /** Lookahead token currently being inspected; replaced by parser_advance. */
    Token current_token;
    /** Heap array of declared function names; released by parser_destroy. */
    char** declared_functions;
    /** Number of names stored in declared_functions. */
    int declared_function_count;
    /** Allocated capacity of declared_functions. */
    int declared_function_capacity;
    /** Non-zero while inside an unsafe block. */
    int is_unsafe_mode;
    /** Arena-owned name of the class being parsed, or NULL at top level. */
    char* current_class;
    /** Arena backing parsed AST nodes and parser scratch storage. */
    KrtArena* arena;
    /** Number of syntax errors reported so far. */
    int error_count;
    /** Current expression recursion depth. */
    int expression_depth;
    /** Source file name used in diagnostics, or NULL when unknown. */
    const char* source_name;
} Parser;

/**
 * @brief Report a parse error and increment the parser's error count.
 * @param parser Parser to record the error on; NULL is ignored.
 * @param line 1-based line number.
 * @param col 1-based column number.
 * @param format printf-style message format.
 * @param ... Arguments for format.
 */
void parser_report_error(Parser* parser, int line, int col, const char* format, ...) KRT_PRINTF_FORMAT(4, 5);

/**
 * @brief Create a parser with the default arena size.
 * @param lexer Lexer supplying tokens; must not be NULL.
 * @return New parser, or NULL when lexer is NULL or allocation fails.
 */
Parser* parser_create(Lexer* lexer);

/**
 * @brief Create a parser with an explicit arena size.
 * @param lexer Lexer supplying tokens; must not be NULL.
 * @param arena_size Initial arena size in bytes; 0 selects the default arena size.
 * @return New parser, or NULL when lexer is NULL or allocation fails.
 */
Parser* parser_create_with_arena(Lexer* lexer, size_t arena_size);

/**
 * @brief Destroy a parser and release its declared-function table and arena.
 * @param parser Parser to destroy; NULL is ignored.
 */
void parser_destroy(Parser* parser);

/**
 * @brief Parse the whole token stream into an AST_PROGRAM node.
 * @param parser Parser to run; NULL returns NULL.
 * @return Arena-owned program node, or NULL on unrecoverable error.
 * @note Syntax errors are reported on parser and counted in error_count.
 */
ASTNode* parser_parse(Parser* parser);

/**
 * @brief Parse a try/catch/finally statement.
 * @param parser Parser positioned at 'try'.
 * @return Arena-owned AST_TRY_STATEMENT node, or NULL after reporting an error.
 */
ASTNode* KrtParserParseTryStatement(Parser* parser);

/**
 * @brief Parse a throw statement.
 * @param parser Parser positioned at 'throw'.
 * @return Arena-owned AST_THROW_STATEMENT node, or NULL after reporting an error.
 */
ASTNode* KrtParserParseThrowStatement(Parser* parser);

/**
 * @brief Parse a switch statement with case/default clauses.
 * @param parser Parser positioned at 'switch'.
 * @return Arena-owned AST_SWITCH_STATEMENT node, or NULL after reporting an error.
 */
ASTNode* parser_parse_switch_statement(Parser* parser);

/**
 * @brief Parse a foreach loop.
 * @param parser Parser positioned at 'foreach'.
 * @return Arena-owned AST_FOREACH_STATEMENT node, or NULL after reporting an error.
 */
ASTNode* parser_parse_foreach_statement(Parser* parser);

#endif
