#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "Accelerator.h"
#include "ParserBase.h"

#define KRT_PARSER_DEFAULT_ARENA_SIZE (128 * 1024)
#define KRT_PARSER_FUNCTION_CAPACITY_INIT 16

void parser_advance(Parser* parser) {
    if (!parser) {
        return;
    }
    token_free(&parser->current_token);
    parser->current_token = lexer_next_token(parser->lexer);
}

void parser_add_declared_function(Parser* parser, const char* func_name) {
    if (!parser || !func_name) {
        return;
    }
    for (int i = 0; i < parser->declared_function_count; i++) {
        if (strcmp(parser->declared_functions[i], func_name) == 0) {
            return;
        }
    }
    if (parser->declared_function_count >= parser->declared_function_capacity) {
        if (parser->declared_function_capacity > INT_MAX / 2) {
            parser_report_error(parser, parser->current_token.line, parser->current_token.column,
                                "declared function table exceeds supported size");
            return;
        }
        int new_capacity = parser->declared_function_capacity == 0 ? KRT_PARSER_FUNCTION_CAPACITY_INIT
                                                                   : parser->declared_function_capacity * 2;
        char** new_functions = (char**)KRT_REALLOC(parser->declared_functions, (size_t)new_capacity * sizeof(char*));
        if (!new_functions) {
            parser_report_error(parser, parser->current_token.line, parser->current_token.column,
                                "out of memory while recording declared function '%s'", func_name);
            return;
        }
        parser->declared_functions = new_functions;
        parser->declared_function_capacity = new_capacity;
    }
    char* copy = KRT_STRDUP(func_name);
    if (!copy) {
        parser_report_error(parser, parser->current_token.line, parser->current_token.column,
                            "out of memory while recording declared function '%s'", func_name);
        return;
    }
    parser->declared_functions[parser->declared_function_count++] = copy;
}

void parser_report_error(Parser* parser, int line, int col, const char* format, ...) {
    if (!parser) {
        return;
    }
    parser->error_count++;
    char body[512];
    va_list args;
    va_start(args, format);
    vsnprintf(body, sizeof(body), format, args);
    va_end(args);
    if (parser->source_name) {
        fprintf(stderr, "[KrtError] %s:%d: %s\n", parser->source_name, line, body);
    } else {
        fprintf(stderr, "[KrtError] %d:%d: %s\n", line, col, body);
    }
    fflush(stderr);
}

Parser* parser_create(Lexer* lexer) {
    return parser_create_with_arena(lexer, KRT_PARSER_DEFAULT_ARENA_SIZE);
}

Parser* parser_create_with_arena(Lexer* lexer, size_t arena_size) {
    if (!lexer) {
        return NULL;
    }
    Parser* parser = (Parser*)KRT_MALLOC(sizeof(Parser));
    if (!parser) {
        return NULL;
    }
    parser->lexer = lexer;
    parser->current_token = lexer_next_token(lexer);
    parser->declared_functions = NULL;
    parser->declared_function_count = 0;
    parser->declared_function_capacity = 0;
    parser->is_unsafe_mode = 0;
    parser->current_class = NULL;
    parser->error_count = 0;
    parser->expression_depth = 0;
    parser->source_name = NULL;

    if (arena_size == 0) {
        arena_size = KRT_PARSER_DEFAULT_ARENA_SIZE;
    }
    parser->arena = KrtArenaCreateLocal(arena_size);
    if (!parser->arena) {
        KRT_FREE(parser);
        return NULL;
    }

    return parser;
}

void parser_destroy(Parser* parser) {
    if (!parser) {
        return;
    }
    if (parser->declared_functions) {
        for (int i = 0; i < parser->declared_function_count; i++) {
            KRT_FREE(parser->declared_functions[i]);
        }
        KRT_FREE(parser->declared_functions);
    }
    if (parser->arena) {
        KrtArenaDestroy(parser->arena);
    }
    KRT_FREE(parser);
}

int parser_is_type_keyword(KrtTokenType type) {
    switch (type) {
#define KRT_INTEGER_WIDTH(bits)                                                                                        \
    case TOKEN_INT##bits:                                                                                              \
    case TOKEN_UINT##bits:
#include "../../../Core/Utils/IntegerWidths.def"
#undef KRT_INTEGER_WIDTH
    case TOKEN_FLOAT32:
    case TOKEN_FLOAT64:
    case TOKEN_BOOL:
    case TOKEN_TYPE_STRING:
    case TOKEN_OBJECT:
    case TOKEN_CHAR:
    case TOKEN_VOID:
        return 1;
    default:
        return 0;
    }
}
#include "PointerTypes.inc"
