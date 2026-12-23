#ifndef KRT_LEXER_H
#define KRT_LEXER_H

#include <stdio.h>
#include <stdlib.h>
#include "../../../Core/Memory/Arena.h"

typedef enum {
    TOKEN_EOF,
    TOKEN_IDENTIFIER,
    TOKEN_NUMBER,
    TOKEN_STRING,
    TOKEN_CHAR_LITERAL,
    TOKEN_TYPE_STRING,
    TOKEN_OBJECT,
    TOKEN_PLUS,
    TOKEN_MINUS,
    TOKEN_MULTIPLY,
    TOKEN_DIVIDE,
    TOKEN_MODULO,
    TOKEN_ASSIGN,
    TOKEN_EQUAL,
    TOKEN_NOT_EQUAL,
    TOKEN_LESS,
    TOKEN_GREATER,
    TOKEN_LESS_EQUAL,
    TOKEN_GREATER_EQUAL,
    TOKEN_LEFT_PAREN,
    TOKEN_RIGHT_PAREN,
    TOKEN_LEFT_BRACE,
    TOKEN_RIGHT_BRACE,
    TOKEN_LEFT_BRACKET,
    TOKEN_RIGHT_BRACKET,
    TOKEN_COMMA,
    TOKEN_SEMICOLON,
    TOKEN_COLON,
    TOKEN_DOUBLE_COLON,
    TOKEN_DOT,
    TOKEN_ARROW,
    TOKEN_PIPE,
    TOKEN_DOLLAR,
    TOKEN_FUNCTION,
    TOKEN_FN,
    TOKEN_VAR,
    TOKEN_LET,
    TOKEN_IF,
    TOKEN_ELSE,
    TOKEN_WHILE,
    TOKEN_DO,
    TOKEN_FOR,
    TOKEN_FOREACH,
    TOKEN_IN,
    TOKEN_RETURN,
    TOKEN_PRINT,
    TOKEN_TRUE,
    TOKEN_FALSE,
    TOKEN_NULL,
    TOKEN_UNDERSCORE,
    TOKEN_FIXED,
    TOKEN_ASYNC,
    TOKEN_AWAIT,
    TOKEN_AND,
    TOKEN_OR,
    TOKEN_NOT,
    TOKEN_NEW,
    TOKEN_DELETE,
    TOKEN_CLASS,
    TOKEN_STRUCT,
    TOKEN_INTERFACE,
    TOKEN_ENUM,
    TOKEN_NAMESPACE,
    TOKEN_THIS,
    TOKEN_BASE,
    TOKEN_PUBLIC,
    TOKEN_PRIVATE,
    TOKEN_PROTECTED,
    TOKEN_STATIC,
    TOKEN_VIRTUAL,
    TOKEN_ABSTRACT,
    TOKEN_OVERRIDE,
    TOKEN_USING,
    TOKEN_CONSOLE,
    TOKEN_INCREMENT,
    TOKEN_DECREMENT,
    TOKEN_PLUS_ASSIGN,
    TOKEN_MINUS_ASSIGN,
    TOKEN_MUL_ASSIGN,
    TOKEN_DIV_ASSIGN,
    TOKEN_MOD_ASSIGN,
#define KRT_INTEGER_WIDTH(bits) TOKEN_INT##bits,
#include "../../../Core/Utils/IntegerWidths.def"
#undef KRT_INTEGER_WIDTH
#define KRT_INTEGER_WIDTH(bits) TOKEN_UINT##bits,
#include "../../../Core/Utils/IntegerWidths.def"
#undef KRT_INTEGER_WIDTH
    TOKEN_FLOAT32,
    TOKEN_FLOAT64,
    TOKEN_BOOL,
    TOKEN_CHAR,
    TOKEN_VOID,
    TOKEN_TILDE,
    TOKEN_BITWISE_AND,
    TOKEN_BITWISE_OR,
    TOKEN_BITWISE_XOR,
    TOKEN_LSHIFT,
    TOKEN_RSHIFT,
    TOKEN_UNSAFE,
    TOKEN_POINT,
    TOKEN_POWER,

    TOKEN_TRY,
    TOKEN_CATCH,
    TOKEN_FINALLY,
    TOKEN_THROW,
    TOKEN_EXCEPTION,

    TOKEN_TEMPLATE,
    TOKEN_TYPENAME,
    TOKEN_WHERE,
    TOKEN_QUESTION,
    TOKEN_QUESTION_COLON,
    TOKEN_NULL_COALESCING,
    TOKEN_QUESTION_DOT,

    TOKEN_SWITCH,
    TOKEN_CASE,
    TOKEN_BREAK,
    TOKEN_CONTINUE,
    TOKEN_DEFAULT,

    TOKEN_GET,
    TOKEN_SET,
    TOKEN_FROM,
    TOKEN_SELECT,

    TOKEN_ORDERBY,
    TOKEN_GROUP,
    TOKEN_BY,
    TOKEN_JOIN,
    TOKEN_ON,
    TOKEN_EQUALS,
    TOKEN_INTO,
    TOKEN_LAMBDA,
    TOKEN_ATTRIBUTE,

    TOKEN_IS,
    TOKEN_AS,
    TOKEN_CONST,
    TOKEN_EXTERN,
    TOKEN_YIELD,
    TOKEN_LOCK,
    TOKEN_MATCH,
    TOKEN_WITH,
    TOKEN_WHEN,
    TOKEN_PARAMS,
    TOKEN_OPERATOR,
    TOKEN_DELEGATE,
    TOKEN_SIZEOF,
    TOKEN_STACKALLOC,

    TOKEN_OP_ADDITION,
    TOKEN_OP_SUBTRACTION,
    TOKEN_OP_MULTIPLY,
    TOKEN_OP_DIVISION,
    TOKEN_OP_MODULO,
    TOKEN_OP_EQUALITY,
    TOKEN_OP_INEQUALITY,
    TOKEN_OP_LESS,
    TOKEN_OP_GREATER,
    TOKEN_OP_LESS_EQUAL,
    TOKEN_OP_GREATER_EQUAL,
    TOKEN_OP_BITWISE_AND,
    TOKEN_OP_BITWISE_OR,
    TOKEN_OP_BITWISE_XOR,
    TOKEN_OP_LEFT_SHIFT,
    TOKEN_OP_RIGHT_SHIFT,
    TOKEN_OP_UNARY_PLUS,
    TOKEN_OP_UNARY_MINUS,
    TOKEN_OP_LOGICAL_NOT,
    TOKEN_OP_BITWISE_NOT,
    TOKEN_OP_INCREMENT,
    TOKEN_OP_DECREMENT,
    TOKEN_OP_TRUE,
    TOKEN_OP_FALSE,
    TOKEN_OP_IMPLICIT,
    TOKEN_OP_EXPLICIT,

    TOKEN_AUTO,

    TOKEN_AND_ASSIGN,
    TOKEN_OR_ASSIGN,
    TOKEN_XOR_ASSIGN,
    TOKEN_LSHIFT_ASSIGN,
    TOKEN_RSHIFT_ASSIGN,

    TOKEN_UNKNOWN
} KrtTokenType;

/** @brief One token produced by the lexer. */
typedef struct {
    /** Token kind. */
    KrtTokenType type;
    /** Text owned by the lexer arena; valid until lexer_destroy. */
    char* value;
    /** 1-based line where the token starts. */
    int line;
    /** 1-based column where the token starts. */
    int column;
} Token;

/** @brief Lexer state for one source buffer. */
typedef struct {
    /** Source text being scanned; points at source_owned when copied. */
    const char* source;
    /** Heap copy of the source text, or NULL when the caller's buffer is used. */
    char* source_owned;
    /** Current byte offset into source. */
    int position;
    /** 1-based current line. */
    int line;
    /** 1-based current column. */
    int column;
    /** Arena owning token text; released by lexer_destroy. */
    KrtArena* arena;
    /** Number of lexical errors reported so far. */
    int error_count;
    /** Line of the most recent lexical error. */
    int error_line;
    /** Message of the most recent lexical error. */
    char error_message[256];
} Lexer;

/** @brief Snapshot of a lexer's scan and error state for lookahead rewind. */
typedef struct {
    /** Saved byte offset into source. */
    int position;
    /** Saved 1-based line. */
    int line;
    /** Saved 1-based column. */
    int column;
    /** Saved lexical error count. */
    int error_count;
    /** Saved line of the most recent lexical error. */
    int error_line;
    /** Saved message of the most recent lexical error. */
    char error_message[256];
} KrtLexerState;

/**
 * @brief Create a lexer over a NUL-terminated source buffer.
 * @param source Source text; copied into the lexer when non-NULL.
 * @return New lexer, or NULL when source is NULL or allocation fails.
 */
Lexer* lexer_create(const char* source);

/**
 * @brief Destroy a lexer, its arena (including all Token.value strings) and source copy.
 * @param lexer Lexer to destroy; NULL is ignored.
 */
void lexer_destroy(Lexer* lexer);

/** @brief Rewind to the start of the source and clear error state; the arena is kept until lexer_destroy. */
void lexer_reset(Lexer* lexer);

/**
 * @brief Scan and consume the next token.
 * @param lexer Lexer to advance.
 * @return Next token; TOKEN_EOF at end of input. Token.value is arena-owned.
 */
Token lexer_next_token(Lexer* lexer);

/**
 * @brief Peek the next token without consuming it or changing error state.
 * @param lexer Lexer to inspect.
 * @return Next token; TOKEN_EOF at end of input. Token.value is arena-owned.
 */
Token lexer_peek_token(Lexer* lexer);

/** @brief Peek the nth token ahead (1-based); n < 1 yields TOKEN_EOF at the current position. */
Token lexer_peek_nth_token(Lexer* lexer, int n);

/**
 * @brief Release a token; token text is arena-owned, so this is a no-op hook.
 * @param token Token to release; NULL is ignored.
 */
void token_free(Token* token);

/**
 * @brief Capture the lexer's scan position and error state.
 * @param lexer Lexer to snapshot; NULL is ignored.
 * @param state Destination snapshot; NULL is ignored.
 */
void KrtLexerSaveState(const Lexer* lexer, KrtLexerState* state);

/**
 * @brief Restore a snapshot captured by KrtLexerSaveState.
 * @param lexer Lexer to rewind; NULL is ignored.
 * @param state Snapshot to apply; NULL is ignored.
 */
void KrtLexerRestoreState(Lexer* lexer, const KrtLexerState* state);
/** @brief Return the even integer width, or zero for a non-integer token. */
int KrtTokenIntegerBits(KrtTokenType type);
/** @brief Return whether the token represents an unsigned integer type. */
bool KrtTokenIsUnsigned(KrtTokenType type);
/** @brief Return integer storage bytes, or zero for a non-integer token. */
int KrtTokenIntegerSize(KrtTokenType type);
/** @brief Return the requested integer type, or TOKEN_EOF for an unsupported width. */
KrtTokenType KrtTokenIntegerType(int bits, bool is_unsigned);
/** @brief Return the common fixed-width arithmetic type of two integer operands. */
KrtTokenType KrtTokenIntegerCommon(KrtTokenType lhs, KrtTokenType rhs);
/** @brief Return whether the token is a supported compound assignment operator. */
bool KrtTokenIsCompoundAssignment(KrtTokenType type);
/** @brief Return whether the token is a bitwise or shift compound assignment. */
bool KrtTokenIsBitwiseAssignment(KrtTokenType type);

/**
 * @brief Return the diagnostic name of a token kind.
 * @param type Token kind to name.
 * @return Static uppercase name such as "IDENTIFIER"; "UNKNOWN" for unrecognized values.
 */
const char* token_type_to_string(KrtTokenType type);

#endif
