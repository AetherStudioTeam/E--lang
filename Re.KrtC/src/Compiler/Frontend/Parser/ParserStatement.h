#ifndef KRT_PARSER_STATEMENT_H
#define KRT_PARSER_STATEMENT_H

#include "Parser.h"

/**
 * @brief Parse a print statement.
 * @param parser Parser positioned at 'print'.
 * @return Arena-owned AST_PRINT_STATEMENT node, or NULL after reporting an error.
 */
ASTNode* parser_parse_print_statement(Parser* parser);

/**
 * @brief Parse a return statement.
 * @param parser Parser positioned at 'return'.
 * @return Arena-owned AST_RETURN_STATEMENT node, or NULL after reporting an error.
 */
ASTNode* parser_parse_return_statement(Parser* parser);

/**
 * @brief Parse an if/else statement.
 * @param parser Parser positioned at 'if'.
 * @return Arena-owned AST_IF_STATEMENT node, or NULL after reporting an error.
 */
ASTNode* parser_parse_if_statement(Parser* parser);

/**
 * @brief Parse a while loop.
 * @param parser Parser positioned at 'while'.
 * @return Arena-owned AST_WHILE_STATEMENT node, or NULL after reporting an error.
 */
ASTNode* parser_parse_while_statement(Parser* parser);

/**
 * @brief Parse a for loop.
 * @param parser Parser positioned at 'for'.
 * @return Arena-owned AST_FOR_STATEMENT node, or NULL after reporting an error.
 */
ASTNode* parser_parse_for_statement(Parser* parser);

/**
 * @brief Parse a braced block.
 * @param parser Parser positioned at '{'.
 * @return Arena-owned AST_BLOCK node, or NULL after reporting an error.
 */
ASTNode* parser_parse_block(Parser* parser);

/**
 * @brief Parse one statement of any supported kind.
 * @param parser Parser positioned at the statement's first token.
 * @return Arena-owned statement node, or NULL after reporting an error.
 */
ASTNode* parser_parse_statement(Parser* parser);

#endif
