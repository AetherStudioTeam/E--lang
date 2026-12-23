#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "Accelerator.h"
#include "ParserBase.h"
#include "ParserExpression.h"
#include "ParserStatement.h"

#define KRT_PARSER_CREATE_NODE(type, line, col) KrtParserCreateNode(parser, type, line, col)

extern ASTNode* parser_parse_statement(Parser* parser);

ASTNode* parser_parse(Parser* parser) {
    if (!parser) {
        return NULL;
    }

    int line = parser->current_token.line;
    int col = parser->current_token.column;
    ASTNode** statements = NULL;
    int statement_count = 0, capacity = 0;

    while (parser->current_token.type != TOKEN_EOF) {
        int errors_before = parser->error_count;
        ASTNode* stmt = parser_parse_statement(parser);
        if (!stmt) {
            if (parser->error_count == errors_before) {
                parser_report_error(parser, parser->current_token.line, parser->current_token.column,
                                    "unexpected token '%s'", token_type_to_string(parser->current_token.type));
            }
            if (parser->current_token.type != TOKEN_EOF) {
                parser_advance(parser);
            }
            continue;
        }

        if (statement_count == INT_MAX ||
            !KrtParserReserveNodeArray(parser, &statements, &capacity, statement_count + 1, line, col)) {
            return NULL;
        }
        statements[statement_count++] = stmt;
    }

    ASTNode* program = KRT_PARSER_CREATE_NODE(AST_PROGRAM, line, col);
    program->data.block.statements = statements;
    program->data.block.statement_count = statement_count;

    return program;
}
