#ifndef KRT_PARSER_EXPRESSION_H
#define KRT_PARSER_EXPRESSION_H

#include "Parser.h"

/**
 * @brief Parse a call argument list after a callee expression.
 * @param parser Parser positioned at '('.
 * @param callee Callee expression consumed into the call node.
 * @return Arena-owned AST_CALL node, or NULL after reporting an error.
 */
ASTNode* parser_parse_call(Parser* parser, ASTNode* callee);

/**
 * @brief Parse a primary expression (literal, identifier, cast, lambda, ...).
 * @param parser Parser positioned at the first token of the expression.
 * @return Arena-owned expression node, or NULL after reporting an error.
 */
ASTNode* parser_parse_primary(Parser* parser);

/**
 * @brief Return the binary precedence of a token kind.
 * @param type Token kind to classify.
 * @return Precedence from 1 to 10, or 0 when the token is not a binary operator.
 */
int get_operator_precedence(KrtTokenType type);

/**
 * @brief Parse a binary expression at or above the given precedence.
 * @param parser Parser positioned at the left operand.
 * @param precedence Minimum precedence accepted at this level.
 * @return Arena-owned expression node, or NULL after reporting an error.
 */
ASTNode* parser_parse_binary_operation(Parser* parser, int precedence);

/**
 * @brief Parse a primary expression followed by postfix operators.
 * @param parser Parser positioned at the first token of the expression.
 * @return Arena-owned expression node, or NULL after reporting an error.
 */
ASTNode* parser_parse_postfix_expression(Parser* parser);

/**
 * @brief Parse a ternary conditional expression.
 * @param parser Parser positioned at the condition.
 * @return Arena-owned expression node, or NULL after reporting an error.
 */
ASTNode* parser_parse_ternary_operation(Parser* parser);

/**
 * @brief Parse a full expression.
 * @param parser Parser positioned at the first token of the expression.
 * @return Arena-owned expression node, or NULL after reporting an error.
 */
ASTNode* parser_parse_expression(Parser* parser);

#endif
