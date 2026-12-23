#ifndef KRT_PARSER_BASE_H
#define KRT_PARSER_BASE_H

#include "Parser.h"
#include <limits.h>
#include "../../../Core/Utils/KrtCommon.h"

/** @brief Allocate parser-owned storage; allocation failure is a fatal compiler error. */
static inline void* KrtParserAlloc(Parser* parser, size_t size) {
    void* data = KrtArenaAlloc(parser->arena, size ? size : 1);
    if (!data) {
        KRT_COMPILE_ERROR("Out of memory while parsing source");
    }
    return data;
}

/** @brief Copy text into the parser arena; NULL input remains NULL, OOM is fatal. */
static inline char* KrtParserStrdup(Parser* parser, const char* text) {
    if (!text) {
        return NULL;
    }
    size_t size = strlen(text) + 1;
    char* copy = KrtParserAlloc(parser, size);
    memcpy(copy, text, size);
    return copy;
}

/** @brief Create a parser-owned AST node, reporting allocation failure as fatal. */
static inline ASTNode* KrtParserCreateNode(Parser* parser, ASTNodeType type, int line, int column) {
    ASTNode* node = ast_create_node_arena(type, line, column, parser->arena);
    if (!node) {
        KRT_COMPILE_ERROR("Out of memory while creating syntax node");
    }
    return node;
}

/** @brief Report a parse error and return NULL (convenience for expression parsers). */
static inline ASTNode* KrtParserFail(Parser* parser, int line, int col, const char* message) {
    parser_report_error(parser, line, col, "%s", message);
    return NULL;
}

/*
 * Growable parser-owned lists.  They live in the parser arena, so they are
 * reclaimed with the AST and must not be passed to KRT_FREE/KRT_REALLOC.
 */

/**
 * @brief Ensure a parser-arena ASTNode* array can hold at least needed entries.
 * @param parser Parser whose arena backs the array.
 * @param items Array pointer updated when the storage moves.
 * @param capacity Current capacity, updated to the new capacity on success.
 * @param needed Minimum required entry count.
 * @param line Line reported when the arena resize fails.
 * @param col Column reported when the arena resize fails.
 * @return true when the array has room; false after reporting an allocation error.
 */
static inline bool KrtParserReserveNodeArray(Parser* parser, ASTNode*** items, int* capacity, int needed, int line,
                                             int col) {
    if (needed <= *capacity) {
        return true;
    }

    int new_capacity = *capacity > 0 ? *capacity : 8;
    while (new_capacity < needed) {
        if (new_capacity > INT_MAX / 2) {
            new_capacity = needed;
            break;
        }
        new_capacity *= 2;
    }

    ASTNode** resized = (ASTNode**)KrtArenaRealloc(parser->arena, *items, (size_t)(*capacity) * sizeof(ASTNode*),
                                                   (size_t)new_capacity * sizeof(ASTNode*));
    if (!resized) {
        parser_report_error(parser, line, col, "out of memory while building a statement list");
        return false;
    }

    *items = resized;
    *capacity = new_capacity;
    return true;
}

/**
 * @brief Ensure a parser-arena char* array can hold at least needed entries.
 * @param parser Parser whose arena backs the array.
 * @param items Array pointer updated when the storage moves.
 * @param capacity Current capacity, updated to the new capacity on success.
 * @param needed Minimum required entry count.
 * @param line Line reported when the arena resize fails.
 * @param col Column reported when the arena resize fails.
 * @return true when the array has room; false after reporting an allocation error.
 */
static inline bool KrtParserReserveStringArray(Parser* parser, char*** items, int* capacity, int needed, int line,
                                               int col) {
    if (needed <= *capacity) {
        return true;
    }

    int new_capacity = *capacity > 0 ? *capacity : 8;
    while (new_capacity < needed) {
        if (new_capacity > INT_MAX / 2) {
            new_capacity = needed;
            break;
        }
        new_capacity *= 2;
    }

    char** resized = (char**)KrtArenaRealloc(parser->arena, *items, (size_t)(*capacity) * sizeof(char*),
                                             (size_t)new_capacity * sizeof(char*));
    if (!resized) {
        parser_report_error(parser, line, col, "out of memory while building a qualified name");
        return false;
    }

    *items = resized;
    *capacity = new_capacity;
    return true;
}

/**
 * @brief Record a declared function name in the parser's deduplicated table.
 * @param parser Parser that owns the table; NULL is ignored.
 * @param func_name Null-terminated name copied into the table; NULL is ignored.
 * @note Duplicate names are ignored; allocation failure is reported on the parser.
 */
void parser_add_declared_function(Parser* parser, const char* func_name);

/**
 * @brief Return whether a token kind names a built-in type keyword.
 * @param type Token kind to classify.
 * @return 1 for built-in type keywords, 0 otherwise.
 */
int parser_is_type_keyword(KrtTokenType type);

/**
 * @brief Consume the current token and load the next token from the lexer.
 * @param parser Parser to advance; NULL is ignored.
 */
void parser_advance(Parser* parser);
/** @brief Parse a complete source type into type; report syntax errors and return false. */
bool KrtParseSourceType(Parser* parser, KrtSourceType* type);
/** @brief Parse an arena-owned qualified/generic type name; return NULL on invalid syntax. */
char* KrtParseNamedType(Parser* parser);

#endif
