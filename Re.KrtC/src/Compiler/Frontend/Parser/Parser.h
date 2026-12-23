#ifndef KRT_PARSER_H
#define KRT_PARSER_H

#include "Core/Utils/Attributes.h"

#include "../Lexer/Tokenizer.h"
#include "Ast.h"

typedef struct {
    Lexer* lexer;
    Token current_token;
    char** declared_functions;
    int declared_function_count;
    int declared_function_capacity;
    int is_unsafe_mode;
    char* current_class;
    KrtArena* arena;
    int error_count;
    int expression_depth;
    const char* source_name;
    int hist_type[8];
    int hist_line[8];
    int hist_len;
} Parser;

void parser_report_error(Parser* parser, int line, int col, const char* format, ...) KRT_PRINTF_FORMAT(4, 5);

Parser* parser_create(Lexer* lexer);
/** @brief Create a parser; arena_size 0 selects the default arena size. */
Parser* parser_create_with_arena(Lexer* lexer, size_t arena_size);
void parser_destroy(Parser* parser);
ASTNode* parser_parse(Parser* parser);

ASTNode* parser_parse_try_statement(Parser* parser);
ASTNode* parser_parse_throw_statement(Parser* parser);

ASTNode* parser_parse_switch_statement(Parser* parser);
ASTNode* parser_parse_foreach_statement(Parser* parser);

#endif
