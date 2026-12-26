#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "Accelerator.h"
#include "ParserBase.h"
#include "ParserExpression.h"

ASTNode* parser_parse_statement(Parser* parser);
ASTNode* parser_parse_block(Parser* parser);
ASTNode* parser_parse_namespace_declaration(Parser* parser);
ASTNode* parser_parse_class_declaration(Parser* parser);

#define KRT_PARSER_ALLOC_FROM_ARENA(parser, size) KrtParserAlloc(parser, size)

#define KRT_PARSER_CREATE_NODE(type, line, col) KrtParserCreateNode(parser, type, line, col)
#define KRT_PARSER_STRDUP(s) KrtParserStrdup(parser, s)

#include "EnumParser.inc"

/* Growable ASTNode* list backed by the parser arena.  Arena ownership means the
 * array needs no separate free: the whole arena is released with the AST. */
static bool parser_reserve_node_array(Parser* parser, ASTNode*** items, int* capacity, int needed, int line, int col) {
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

static bool parser_reserve_string_array(Parser* parser, char*** items, int* capacity, int needed, int line, int col) {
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

static bool parser_is_delegate_type_token(KrtTokenType type) {
    return parser_is_type_keyword(type) || type == TOKEN_IDENTIFIER || type == TOKEN_FN;
}

static KrtTokenType parser_compound_base_operator(KrtTokenType op) {
    switch (op) {
    case TOKEN_PLUS_ASSIGN:
        return TOKEN_PLUS;
    case TOKEN_MINUS_ASSIGN:
        return TOKEN_MINUS;
    case TOKEN_MUL_ASSIGN:
        return TOKEN_MULTIPLY;
    case TOKEN_DIV_ASSIGN:
        return TOKEN_DIVIDE;
    case TOKEN_MOD_ASSIGN:
        return TOKEN_MODULO;
    case TOKEN_AND_ASSIGN:
        return TOKEN_BITWISE_AND;
    case TOKEN_OR_ASSIGN:
        return TOKEN_BITWISE_OR;
    case TOKEN_XOR_ASSIGN:
        return TOKEN_BITWISE_XOR;
    case TOKEN_LSHIFT_ASSIGN:
        return TOKEN_LSHIFT;
    case TOKEN_RSHIFT_ASSIGN:
        return TOKEN_RSHIFT;
    default:
        return TOKEN_UNKNOWN;
    }
}

typedef struct {
    Lexer* lexer;
    KrtLexerState saved_state;
    KrtTokenType current;
    int count;
} ParserLookahead;

static void parser_lookahead_begin(Parser* parser, ParserLookahead* look) {
    look->lexer = parser->lexer;
    KrtLexerSaveState(parser->lexer, &look->saved_state);
    look->current = parser->current_token.type;
    look->count = 0;
}

static KrtTokenType parser_lookahead_advance(ParserLookahead* look) {
    Token token = lexer_next_token(look->lexer);
    look->current = token.type;
    token_free(&token);
    look->count++;
    return look->current;
}

static void parser_lookahead_end(ParserLookahead* look) {
    KrtLexerRestoreState(look->lexer, &look->saved_state);
}

static bool parser_fixed_declaration_type_ahead(ParserLookahead* look, KrtTokenType first) {
    if (first == TOKEN_FN || first == TOKEN_EOF) {
        return false;
    }
    if (parser_is_type_keyword(first)) {
        parser_lookahead_advance(look);
        return true;
    }
    if (first != TOKEN_IDENTIFIER) {
        return false;
    }
    parser_lookahead_advance(look);
    for (;;) {
        KrtTokenType next = look->current;
        if (next == TOKEN_DOT) {
            parser_lookahead_advance(look);
            KrtTokenType member = look->current;
            if (member != TOKEN_IDENTIFIER && member != TOKEN_OBJECT) {
                return false;
            }
            parser_lookahead_advance(look);
        } else if (next == TOKEN_LESS) {
            int depth = 0;
            do {
                KrtTokenType angle = look->current;
                if (angle == TOKEN_LESS) {
                    depth++;
                } else if (angle == TOKEN_GREATER) {
                    depth--;
                } else if (angle == TOKEN_RSHIFT) {
                    depth -= 2;
                } else if (angle == TOKEN_EOF || angle == TOKEN_SEMICOLON || angle == TOKEN_LEFT_BRACE) {
                    return false;
                }
                parser_lookahead_advance(look);
            } while (depth > 0);
            if (depth != 0) {
                return false;
            }
        } else {
            break;
        }
    }
    return true;
}

static bool parser_fixed_declaration_ahead(Parser* parser) {
    ParserLookahead look;
    parser_lookahead_begin(parser, &look);
    KrtTokenType first = look.current;
    if (first == TOKEN_IDENTIFIER && parser->current_token.value && strcmp(parser->current_token.value, "ref") == 0) {
        first = parser_lookahead_advance(&look);
    }
    bool result = false;
    if (parser_fixed_declaration_type_ahead(&look, first)) {
        while (look.current == TOKEN_MULTIPLY || look.current == TOKEN_POWER || look.current == TOKEN_QUESTION) {
            parser_lookahead_advance(&look);
        }
        KrtTokenType name = look.current;
        if (name == TOKEN_IDENTIFIER || name == TOKEN_OBJECT) {
            parser_lookahead_advance(&look);
            result = look.current == TOKEN_ASSIGN;
        }
    }
    parser_lookahead_end(&look);
    return result;
}

static ASTNode* parser_parse_function_declaration(Parser* parser) {
    int line = parser->current_token.line;
    int col = parser->current_token.column;

    KrtSourceType return_source;
    if (!KrtParseSourceType(parser, &return_source)) {
        return NULL;
    }
    KrtTokenType return_type = KrtSourceStorage(return_source);

    if (parser->current_token.type != TOKEN_IDENTIFIER) {
        return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                             "expected function name");
    }

    char* func_name = KrtParserStrdup(parser, parser->current_token.value);
    parser_advance(parser);

    if (parser->current_token.type != TOKEN_LEFT_PAREN) {
        return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                             "expected '(' after function name");
    }
    parser_advance(parser);

    char** param_names = NULL;
    KrtTokenType* param_types = NULL;
    int* param_is_params = NULL;
    int* param_is_array = NULL;
    int param_count = 0;
    int param_capacity = 8;
    KrtSourceType* source_params = KrtParserAlloc(parser, param_capacity * sizeof(*source_params));

    param_names = (char**)KrtParserAlloc(parser, param_capacity * sizeof(char*));
    param_types = (KrtTokenType*)KrtParserAlloc(parser, param_capacity * sizeof(KrtTokenType));
    param_is_params = (int*)KrtParserAlloc(parser, param_capacity * sizeof(int));
    param_is_array = (int*)KrtParserAlloc(parser, param_capacity * sizeof(int));

    while (parser->current_token.type != TOKEN_RIGHT_PAREN && parser->current_token.type != TOKEN_EOF) {
        if (param_count >= param_capacity) {
            if (param_capacity > INT_MAX / 2) {
                KRT_COMPILE_ERROR("Parser collection exceeds supported size");
            }
            param_capacity *= 2;
            KrtSourceType* new_source = KrtParserAlloc(parser, param_capacity * sizeof(*new_source));
            memcpy(new_source, source_params, param_count * sizeof(*new_source));
            source_params = new_source;
            char** new_names = (char**)KrtParserAlloc(parser, param_capacity * sizeof(char*));
            KrtTokenType* new_types = (KrtTokenType*)KrtParserAlloc(parser, param_capacity * sizeof(KrtTokenType));
            int* new_is_params = (int*)KrtParserAlloc(parser, param_capacity * sizeof(int));
            int* new_is_array = (int*)KrtParserAlloc(parser, param_capacity * sizeof(int));
            memcpy(new_names, param_names, param_count * sizeof(char*));
            memcpy(new_types, param_types, param_count * sizeof(KrtTokenType));
            memcpy(new_is_params, param_is_params, param_count * sizeof(int));
            memcpy(new_is_array, param_is_array, param_count * sizeof(int));
            param_names = new_names;
            param_types = new_types;
            param_is_params = new_is_params;
            param_is_array = new_is_array;
        }

        if (!KrtParseSourceType(parser, &source_params[param_count])) {
            return NULL;
        }
        KrtTokenType ptype = KrtSourceStorage(source_params[param_count]);

        int is_array_param = source_params[param_count].is_array ? 1 : 0;
        if (parser->current_token.type == TOKEN_LEFT_BRACKET) {
            parser_advance(parser);
            if (parser->current_token.type != TOKEN_RIGHT_BRACKET) {
                return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                                     "expected ']' after array parameter type");
            }
            parser_advance(parser);
            is_array_param = 1;
        }

        if (parser->current_token.type != TOKEN_IDENTIFIER && parser->current_token.type != TOKEN_OBJECT) {
            return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                                 "expected parameter name");
        }

        param_names[param_count] = KrtParserStrdup(parser, parser->current_token.value);
        param_types[param_count] = ptype;
        param_is_params[param_count] = 1;
        param_is_array[param_count] = is_array_param;
        source_params[param_count].is_array_parameter = is_array_param;
        param_count++;

        parser_advance(parser);

        if (parser->current_token.type == TOKEN_COMMA) {
            parser_advance(parser);
        }
    }

    if (parser->current_token.type != TOKEN_RIGHT_PAREN) {
        return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                             "expected ')' after function parameters");
    }
    parser_advance(parser);

    /* ': base(args)' constructor initializer, C#-style. Only valid on a
     * constructor; semantic analysis rejects it elsewhere. */
    ASTNode* base_initializer = NULL;
    if (parser->current_token.type == TOKEN_COLON) {
        int colon_line = parser->current_token.line;
        int colon_column = parser->current_token.column;
        parser_advance(parser);
        if (parser->current_token.type != TOKEN_BASE) {
            return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                                 "expected 'base' after ':' in constructor initializer");
        }
        parser_advance(parser);
        if (parser->current_token.type != TOKEN_LEFT_PAREN) {
            return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                                 "expected '(' after 'base' in constructor initializer");
        }
        parser_advance(parser);

        base_initializer = KrtParserCreateNode(parser, AST_ARRAY_LITERAL, colon_line, colon_column);
        if (!base_initializer) {
            return NULL;
        }
        base_initializer->data.array_literal.elements = NULL;
        base_initializer->data.array_literal.element_count = 0;
        int capacity = 0;
        while (parser->current_token.type != TOKEN_RIGHT_PAREN && parser->current_token.type != TOKEN_EOF) {
            ASTNode* argument = parser_parse_expression(parser);
            if (!argument) {
                ast_destroy_node(base_initializer);
                return NULL;
            }
            if (base_initializer->data.array_literal.element_count >= capacity) {
                int next_capacity = capacity == 0 ? 4 : capacity * 2;
                ASTNode** grown = (ASTNode**)KRT_REALLOC(
                    base_initializer->data.array_literal.elements, (size_t)next_capacity * sizeof(ASTNode*));
                if (!grown) {
                    ast_destroy_node(argument);
                    ast_destroy_node(base_initializer);
                    parser_report_error(parser, parser->current_token.line, parser->current_token.column,
                                        "out of memory while parsing base initializer");
                    return NULL;
                }
                base_initializer->data.array_literal.elements = grown;
                capacity = next_capacity;
            }
            base_initializer->data.array_literal.elements[base_initializer->data.array_literal.element_count++] =
                argument;
            if (parser->current_token.type == TOKEN_COMMA) {
                parser_advance(parser);
                continue;
            }
            break;
        }
        if (parser->current_token.type != TOKEN_RIGHT_PAREN) {
            ast_destroy_node(base_initializer);
            return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                                 "expected ')' after base initializer arguments");
        }
        parser_advance(parser);
    }

    ASTNode* body = NULL;
    if (parser->current_token.type == TOKEN_LEFT_BRACE) {
        body = parser_parse_block(parser);
        if (!body) {
            return NULL;
        }
    } else if (parser->current_token.type == TOKEN_SEMICOLON) {
        /* Bodyless declaration: an interface member or a forward
         * declaration.  It still has a signature worth registering. */
        parser_advance(parser);
    } else {
        return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                             "expected '{' or ';' after function declaration");
    }

    ASTNode* node = KrtParserCreateNode(parser, AST_FUNCTION_DECLARATION, line, col);

    node->data.function_decl.name = func_name;
    node->data.function_decl.parameters = param_names;
    node->data.function_decl.parameter_count = param_count;
    node->data.function_decl.parameter_types = param_types;
    node->data.function_decl.parameter_is_params = param_is_params;
    node->data.function_decl.parameter_is_nullable = NULL;
    node->data.function_decl.parameter_is_array = param_is_array;
    node->data.function_decl.parameter_default_values = NULL;
    node->data.function_decl.body = body;
    node->data.function_decl.base_initializer = base_initializer;
    node->data.function_decl.return_type = return_type;
    node->data.function_decl.is_async = 0;
    node->function_type = KrtParserAlloc(parser, sizeof(*node->function_type));
    *node->function_type = (KrtFunctionType){return_source, source_params, param_count};

    return node;
}

static ASTNode* parser_parse_declaration_with_modifiers(Parser* parser) {
    int is_static = 0;
    int is_const = 0;
    bool is_virtual = false;
    KrtTokenType access = TOKEN_PUBLIC;
    while (parser->current_token.type == TOKEN_PUBLIC || parser->current_token.type == TOKEN_PRIVATE ||
           parser->current_token.type == TOKEN_PROTECTED || parser->current_token.type == TOKEN_STATIC ||
           parser->current_token.type == TOKEN_CONST || parser->current_token.type == TOKEN_EXTERN ||
           parser->current_token.type == TOKEN_OVERRIDE || parser->current_token.type == TOKEN_VIRTUAL ||
           parser->current_token.type == TOKEN_ABSTRACT) {
        if (parser->current_token.type == TOKEN_STATIC) {
            is_static = 1;
        } else if (parser->current_token.type == TOKEN_CONST) {
            is_const = 1;
        } else if (parser->current_token.type == TOKEN_VIRTUAL || parser->current_token.type == TOKEN_OVERRIDE ||
                   parser->current_token.type == TOKEN_ABSTRACT) {
            is_virtual = true;
        } else if (parser->current_token.type == TOKEN_PRIVATE || parser->current_token.type == TOKEN_PROTECTED) {
            access = parser->current_token.type;
        }
        parser_advance(parser);
    }

    if (parser->current_token.type == TOKEN_CLASS) {
        return parser_parse_class_declaration(parser);
    }

    ASTNode* declaration = parser_parse_statement(parser);
    if (is_static && declaration && declaration->type == AST_FUNCTION_DECLARATION) {
        declaration->type = AST_STATIC_FUNCTION_DECLARATION;
    } else if ((is_static || is_const) && declaration && declaration->type == AST_VARIABLE_DECLARATION) {
        declaration->type = AST_STATIC_VARIABLE_DECLARATION;
        declaration->data.static_variable_decl.is_const = is_const;
    }
    if (declaration) {
        switch (declaration->type) {
        case AST_FUNCTION_DECLARATION:
            declaration->data.function_decl.access = access;
            declaration->data.function_decl.is_virtual |= is_virtual;
            break;
        case AST_STATIC_FUNCTION_DECLARATION:
            declaration->data.static_function_decl.access = access;
            break;
        case AST_VARIABLE_DECLARATION:
        case AST_STATIC_VARIABLE_DECLARATION:
            declaration->data.variable_decl.access = access;
            break;
        default:
            break;
        }
    }
    return declaration;
}

static ASTNode* parser_parse_variable_declaration(Parser* parser) {
    int line = parser->current_token.line;
    int col = parser->current_token.column;
    int is_let = (parser->current_token.type == TOKEN_LET) ? 1 : 0;
    parser_advance(parser);

    KrtTokenType type_token = TOKEN_UNKNOWN;
    char* type_name = NULL;

    int pointer_depth = 0;

    if (parser_is_type_keyword(parser->current_token.type)) {
        type_token = parser->current_token.type;
        parser_advance(parser);

        while ((parser->current_token.type == TOKEN_MULTIPLY || parser->current_token.type == TOKEN_POWER)) {
            pointer_depth += parser->current_token.type == TOKEN_POWER ? 2 : 1;
            parser_advance(parser);
        }
    } else if (parser->current_token.type == TOKEN_IDENTIFIER) {
        type_token = TOKEN_IDENTIFIER;
        type_name = KrtParserStrdup(parser, parser->current_token.value);
        if (!type_name) {
            return NULL;
        }
        parser_advance(parser);

        while ((parser->current_token.type == TOKEN_MULTIPLY || parser->current_token.type == TOKEN_POWER)) {
            pointer_depth += parser->current_token.type == TOKEN_POWER ? 2 : 1;
            parser_advance(parser);
        }
    } else {
        return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                             "expected type in variable declaration");
    }

    char* name = NULL;
    if (parser->current_token.type == TOKEN_IDENTIFIER || parser->current_token.type == TOKEN_OBJECT) {
        name = KrtParserStrdup(parser, parser->current_token.value);
        parser_advance(parser);
    } else if (parser->current_token.type >= TOKEN_OP_ADDITION && parser->current_token.type <= TOKEN_OP_EXPLICIT) {
        const char* op_name = token_type_to_string(parser->current_token.type);
        name = KrtParserStrdup(parser, op_name ? op_name : "op_Unknown");
        parser_advance(parser);
    } else {
        return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                             "expected variable name");
    }

    ASTNode* array_size = NULL;
    bool is_array = false;

    if (parser->current_token.type == TOKEN_LEFT_BRACKET) {
        parser_advance(parser);
        is_array = true;
        if (parser->current_token.type != TOKEN_RIGHT_BRACKET) {
            array_size = parser_parse_expression(parser);
            if (!array_size) {
                return NULL;
            }
        }
        if (parser->current_token.type != TOKEN_RIGHT_BRACKET) {
            parser_report_error(parser, parser->current_token.line, parser->current_token.column,
                                "expected ']' after array size");
            if (array_size) {
                ast_destroy_node(array_size);
            }
            return NULL;
        }
        parser_advance(parser);
    }

    ASTNode* value = NULL;
    if (parser->current_token.type == TOKEN_ASSIGN) {
        parser_advance(parser);
        int errors_before = parser->error_count;
        value = parser_parse_expression(parser);
        if (!value) {
            if (parser->error_count == errors_before) {
                parser_report_error(parser, parser->current_token.line, parser->current_token.column,
                                    "expected expression after '=' in declaration of '%s'", name ? name : "?");
            }
            if (array_size) {
                ast_destroy_node(array_size);
            }
            return NULL;
        }
    }

    if (parser->current_token.type != TOKEN_SEMICOLON) {
        parser_report_error(parser, parser->current_token.line, parser->current_token.column,
                            "expected ';' after declaration of '%s'", name ? name : "?");
        if (value) {
            ast_destroy_node(value);
        }
        if (array_size) {
            ast_destroy_node(array_size);
        }
        return NULL;
    }
    parser_advance(parser);

    ASTNode* node = KrtParserCreateNode(parser, AST_VARIABLE_DECLARATION, line, col);

    node->data.variable_decl.name = name;
    node->data.variable_decl.value = value;
    node->data.variable_decl.type = type_token;
    node->data.variable_decl.template_instantiation_type = type_name;
    node->data.variable_decl.array_size = array_size;
    node->data.variable_decl.is_array = is_array;
    node->data.variable_decl.is_let = is_let;
    node->data.variable_decl.pointer_depth = pointer_depth;
    node->declared_type =
        (KrtSourceType){.token = node->data.variable_decl.type, .pointer_depth = pointer_depth, .type_name = type_name};
    if (pointer_depth) {
        node->data.variable_decl.type = TOKEN_UINT64;
    }

    return node;
}

static ASTNode* parser_parse_variable_declaration_with_type(Parser* parser) {
    int line = parser->current_token.line;
    int col = parser->current_token.column;

    KrtSourceType source;
    if (!KrtParseSourceType(parser, &source)) {
        return NULL;
    }
    KrtTokenType type_token = KrtSourceStorage(source);
    char* type_name = source.type_name;
    int pointer_depth = source.pointer_depth;

    bool is_array = source.is_array;
    if (parser->current_token.type == TOKEN_LEFT_BRACKET) {
        parser_advance(parser);
        if (parser->current_token.type != TOKEN_RIGHT_BRACKET) {
            return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                                 "expected ']' after array type");
        }
        parser_advance(parser);
        is_array = true;
    }

    char* name = NULL;
    if (parser->current_token.type == TOKEN_IDENTIFIER || parser->current_token.type == TOKEN_OBJECT) {
        name = KrtParserStrdup(parser, parser->current_token.value);
        parser_advance(parser);
    } else if (parser->current_token.type >= TOKEN_OP_ADDITION && parser->current_token.type <= TOKEN_OP_EXPLICIT) {
        const char* op_name = token_type_to_string(parser->current_token.type);
        name = KrtParserStrdup(parser, op_name ? op_name : "op_Unknown");
        parser_advance(parser);
    } else {
        return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                             "expected variable name");
    }

    ASTNode* array_size = NULL;

    if (parser->current_token.type == TOKEN_LEFT_BRACKET) {
        parser_advance(parser);
        is_array = true;
        if (parser->current_token.type != TOKEN_RIGHT_BRACKET) {
            array_size = parser_parse_expression(parser);
            if (!array_size) {
                return NULL;
            }
        }
        if (parser->current_token.type != TOKEN_RIGHT_BRACKET) {
            parser_report_error(parser, parser->current_token.line, parser->current_token.column,
                                "expected ']' after array size");
            if (array_size) {
                ast_destroy_node(array_size);
            }
            return NULL;
        }
        parser_advance(parser);
    }

    ASTNode* value = NULL;
    if (parser->current_token.type == TOKEN_ASSIGN) {
        parser_advance(parser);
        value = parser_parse_expression(parser);
        if (!value) {
            parser_report_error(parser, parser->current_token.line, parser->current_token.column,
                                "expected expression after '=' in declaration");
            if (array_size) {
                ast_destroy_node(array_size);
            }
            return NULL;
        }
    }

    if (parser->current_token.type != TOKEN_SEMICOLON) {
        parser_report_error(parser, parser->current_token.line, parser->current_token.column,
                            "expected ';' after declaration");

        if (value) {
            ast_destroy_node(value);
        }
        if (array_size) {
            ast_destroy_node(array_size);
        }
        return NULL;
    }
    parser_advance(parser);

    ASTNode* node = KrtParserCreateNode(parser, AST_VARIABLE_DECLARATION, line, col);

    node->data.variable_decl.name = name;
    node->data.variable_decl.value = value;
    node->data.variable_decl.type = type_token;
    node->data.variable_decl.template_instantiation_type = type_name;
    node->data.variable_decl.array_size = array_size;
    node->data.variable_decl.is_array = is_array;
    node->data.variable_decl.is_let = 0;
    node->data.variable_decl.pointer_depth = pointer_depth;
    node->declared_type = source;
    if (pointer_depth) {
        node->data.variable_decl.type = TOKEN_UINT64;
    }

    return node;
}

static ASTNode* parser_parse_type_inferred_declaration(Parser* parser) {
    ASTNode* node =
        KRT_PARSER_CREATE_NODE(AST_VARIABLE_DECLARATION, parser->current_token.line, parser->current_token.column);
    node->data.variable_decl.is_let = parser->current_token.type == TOKEN_LET;
    parser_advance(parser);
    if (parser->current_token.type != TOKEN_IDENTIFIER) {
        return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                             "expected variable name");
    }
    node->data.variable_decl.name = KRT_PARSER_STRDUP(parser->current_token.value);
    node->data.variable_decl.type = TOKEN_AUTO;
    parser_advance(parser);
    if (parser->current_token.type == TOKEN_COLON) {
        parser_advance(parser);
        if (!KrtParseSourceType(parser, &node->declared_type)) {
            return NULL;
        }
        node->data.variable_decl.type = KrtSourceStorage(node->declared_type);
        node->data.variable_decl.pointer_depth = node->declared_type.pointer_depth;
        node->data.variable_decl.is_nullable = node->declared_type.nullable;
    }
    if (parser->current_token.type == TOKEN_ASSIGN) {
        parser_advance(parser);
        node->data.variable_decl.value = parser_parse_expression(parser);
        if (!node->data.variable_decl.value) {
            goto invalid;
        }
    } else if (node->data.variable_decl.type == TOKEN_AUTO || node->data.variable_decl.is_let) {
        goto invalid;
    }
    if (parser->current_token.type != TOKEN_SEMICOLON) {
        goto invalid;
    }
    parser_advance(parser);
    return node;
invalid:
    parser_report_error(parser, node->line, node->col, "expected variable initializer and ';'");
    return NULL;
}

static ASTNode* parser_parse_assignment_from_left(Parser* parser, ASTNode* left) {
    if (!left) {
        return NULL;
    }

    KrtTokenType operator = parser->current_token.type;
    if (operator != TOKEN_ASSIGN && !KrtTokenIsCompoundAssignment(operator)) {
        return left;
    }

    int line = parser->current_token.line;
    int col = parser->current_token.column;
    parser_advance(parser);

    ASTNode* value = parser_parse_expression(parser);
    if (!value) {
        parser_report_error(parser, line, col, "Expected an assignment value");
        ast_destroy_node(left);
        return NULL;
    }

    if (left->type == AST_POINTER_DEREFERENCE) {
        ASTNode* node = KRT_PARSER_CREATE_NODE(AST_POINTER_ASSIGNMENT, line, col);
        node->data.pointer_assignment.pointer = left->data.pointer_deref.pointer;
        node->data.pointer_assignment.value = value;
        node->data.pointer_assignment.operator = operator;
        return node;
    }
    if (left->type == AST_ARRAY_ACCESS) {
        ASTNode* node = (operator == TOKEN_ASSIGN) ? KRT_PARSER_CREATE_NODE(AST_ARRAY_ASSIGNMENT, line, col)
                                                   : KRT_PARSER_CREATE_NODE(AST_ARRAY_COMPOUND_ASSIGNMENT, line, col);

        if (operator == TOKEN_ASSIGN) {
            node->data.array_assignment.array = left->data.array_access.array;
            node->data.array_assignment.index = left->data.array_access.index;
            node->data.array_assignment.value = value;
        } else {
            node->data.array_compound_assignment.array = left->data.array_access.array;
            node->data.array_compound_assignment.index = left->data.array_access.index;
            node->data.array_compound_assignment.value = value;
            node->data.array_compound_assignment.operator = operator;
        }
        return node;
    } else if (left->type == AST_IDENTIFIER) {
        ASTNode* node = (operator == TOKEN_ASSIGN) ? KrtParserCreateNode(parser, AST_ASSIGNMENT, line, col)
                                                   : KrtParserCreateNode(parser, AST_COMPOUND_ASSIGNMENT, line, col);

        if (operator == TOKEN_ASSIGN) {
            node->data.assignment.name = KrtParserStrdup(parser, left->data.identifier_name);
            if (!node->data.assignment.name) {
                parser_report_error(parser, line, col, "identifier assignment target has no name");
                ast_destroy_node(node);
                ast_destroy_node(left);
                ast_destroy_node(value);
                return NULL;
            }
            node->data.assignment.value = value;
        } else {
            node->data.compound_assignment.name = KrtParserStrdup(parser, left->data.identifier_name);
            if (!node->data.compound_assignment.name) {
                parser_report_error(parser, line, col, "identifier assignment target has no name");
                ast_destroy_node(node);
                ast_destroy_node(left);
                ast_destroy_node(value);
                return NULL;
            }
            node->data.compound_assignment.value = value;
            node->data.compound_assignment.operator = operator;
        }
        ast_destroy_node(left);
        return node;
    } else if (left->type == AST_MEMBER_ACCESS) {
        if (operator == TOKEN_ASSIGN) {
            ASTNode* node = KrtParserCreateNode(parser, AST_BINARY_OPERATION, line, col);
            node->data.binary_op.left = left;
            node->data.binary_op.operator = operator;
            node->data.binary_op.right = value;
            return node;
        }
        KrtTokenType base_op = parser_compound_base_operator(operator);
        if (base_op != TOKEN_UNKNOWN) {
            ASTNode* node = KrtParserCreateNode(parser, AST_BINARY_OPERATION, line, col);
            ASTNode* current = KrtAstClone(parser->arena, left);
            if (!current) {
                ast_destroy_node(left);
                ast_destroy_node(value);
                return KrtParserFail(parser, line, col, "out of memory while lowering member compound assignment");
            }
            ASTNode* combine = KrtParserCreateNode(parser, AST_BINARY_OPERATION, line, col);
            combine->data.binary_op.left = current;
            combine->data.binary_op.operator = base_op;
            combine->data.binary_op.right = value;
            node->data.binary_op.left = left;
            node->data.binary_op.operator = TOKEN_ASSIGN;
            node->data.binary_op.right = combine;
            return node;
        }
    }

    parser_report_error(parser, line, col, "Unsupported assignment target");
    ast_destroy_node(left);
    ast_destroy_node(value);
    return NULL;
}

ASTNode* parser_parse_return_statement(Parser* parser) {
    int line = parser->current_token.line;
    int col = parser->current_token.column;
    parser_advance(parser);

    ASTNode* value = NULL;
    if (parser->current_token.type != TOKEN_SEMICOLON && parser->current_token.type != TOKEN_RIGHT_BRACE &&
        parser->current_token.type != TOKEN_EOF) {
        value = parser_parse_expression(parser);
        if (!value) {
            return NULL;
        }
    }
    /* A return can also be the body of a case or an unbraced if. Those
     * callers need to see the following case/default/else immediately. */
    if (parser->current_token.type == TOKEN_SEMICOLON) {
        parser_advance(parser);
    }

    ASTNode* node = KrtParserCreateNode(parser, AST_RETURN_STATEMENT, line, col);
    node->data.return_stmt.value = value;
    return node;
}

ASTNode* parser_parse_print_statement(Parser* parser) {
    int line = parser->current_token.line;
    int col = parser->current_token.column;
    parser_advance(parser);

    if (parser->current_token.type != TOKEN_LEFT_PAREN) {
        return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                             "expected '(' after 'print'");
    }
    parser_advance(parser);

    ASTNode** values = NULL;
    int count = 0, capacity = 0;

    while (parser->current_token.type != TOKEN_RIGHT_PAREN) {
        if (!parser_reserve_node_array(parser, &values, &capacity, count + 1, line, col)) {
            return NULL;
        }

        ASTNode* value = parser_parse_expression(parser);
        if (!value) {
            break;
        }
        values[count++] = value;

        if (parser->current_token.type == TOKEN_COMMA) {
            parser_advance(parser);
        } else if (parser->current_token.type != TOKEN_RIGHT_PAREN) {
            break;
        }
    }

    if (parser->current_token.type != TOKEN_RIGHT_PAREN) {
        parser_report_error(parser, parser->current_token.line, parser->current_token.column,
                            "expected ')' after print arguments");
        return NULL;
    }
    parser_advance(parser);

    if (parser->current_token.type != TOKEN_SEMICOLON) {
        parser_report_error(parser, parser->current_token.line, parser->current_token.column,
                            "expected ';' after print statement");
        return NULL;
    }
    parser_advance(parser);

    ASTNode* node = KrtParserCreateNode(parser, AST_PRINT_STATEMENT, line, col);
    node->data.print_stmt.values = values;
    node->data.print_stmt.value_count = count;
    node->data.print_stmt.has_newline = true;
    return node;
}

static ASTNode* parser_parse_block_or_statement(Parser* parser) {
    if (parser->current_token.type == TOKEN_LEFT_BRACE) {
        return parser_parse_block(parser);
    }
    int line = parser->current_token.line;
    int col = parser->current_token.column;
    ASTNode* stmt = parser_parse_statement(parser);
    if (!stmt) {
        return NULL;
    }

    ASTNode** statements = (ASTNode**)KrtParserAlloc(parser, sizeof(ASTNode*));
    statements[0] = stmt;

    ASTNode* node = KrtParserCreateNode(parser, AST_BLOCK, line, col);
    node->data.block.statements = statements;
    node->data.block.statement_count = 1;
    return node;
}

ASTNode* parser_parse_if_statement(Parser* parser) {
    int line = parser->current_token.line;
    int col = parser->current_token.column;
    parser_advance(parser);

    if (parser->current_token.type != TOKEN_LEFT_PAREN) {
        return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                             "expected '(' after 'if'");
    }
    parser_advance(parser);

    ASTNode* condition = parser_parse_expression(parser);
    if (!condition) {
        return NULL;
    }

    if (parser->current_token.type != TOKEN_RIGHT_PAREN) {
        parser_report_error(parser, parser->current_token.line, parser->current_token.column,
                            "expected ')' after if condition");
        ast_destroy_node(condition);
        return NULL;
    }
    parser_advance(parser);

    ASTNode* then_branch = parser_parse_block_or_statement(parser);
    if (!then_branch) {
        ast_destroy_node(condition);
        return NULL;
    }

    ASTNode* else_branch = NULL;
    if (parser->current_token.type == TOKEN_ELSE) {
        parser_advance(parser);
        if (parser->current_token.type == TOKEN_IF) {
            else_branch = parser_parse_if_statement(parser);
        } else {
            else_branch = parser_parse_block_or_statement(parser);
        }
        if (!else_branch) {
            ast_destroy_node(condition);
            ast_destroy_node(then_branch);
            return NULL;
        }
    }

    ASTNode* node = KrtParserCreateNode(parser, AST_IF_STATEMENT, line, col);
    node->data.if_stmt.condition = condition;
    node->data.if_stmt.then_branch = then_branch;
    node->data.if_stmt.else_branch = else_branch;
    return node;
}

ASTNode* parser_parse_switch_statement(Parser* parser) {
    int line = parser->current_token.line;
    int col = parser->current_token.column;
    parser_advance(parser);

    if (parser->current_token.type != TOKEN_LEFT_PAREN) {
        parser_report_error(parser, parser->current_token.line, parser->current_token.column,
                            "expected '(' after 'switch'");
        return NULL;
    }
    parser_advance(parser);

    ASTNode* expr = parser_parse_expression(parser);
    if (!expr) {
        return NULL;
    }

    if (parser->current_token.type != TOKEN_RIGHT_PAREN) {
        parser_report_error(parser, parser->current_token.line, parser->current_token.column,
                            "expected ')' after switch expression");
        ast_destroy_node(expr);
        return NULL;
    }
    parser_advance(parser);

    if (parser->current_token.type != TOKEN_LEFT_BRACE) {
        parser_report_error(parser, parser->current_token.line, parser->current_token.column,
                            "expected '{' to open switch body");
        ast_destroy_node(expr);
        return NULL;
    }
    parser_advance(parser);

    ASTNode** cases = NULL;
    int case_count = 0, cap = 0;
    ASTNode* default_case = NULL;

    while (parser->current_token.type != TOKEN_RIGHT_BRACE && parser->current_token.type != TOKEN_EOF) {
        if (parser->current_token.type == TOKEN_CASE) {
            int cline = parser->current_token.line, ccol = parser->current_token.column;
            parser_advance(parser);
            ASTNode* value = parser_parse_expression(parser);
            if (!value) {
                goto cleanup;
            }
            if (parser->current_token.type != TOKEN_COLON) {
                parser_report_error(parser, parser->current_token.line, parser->current_token.column,
                                    "expected ':' after case value");
                ast_destroy_node(value);
                goto cleanup;
            }
            parser_advance(parser);

            ASTNode** stmts = NULL;
            int sc = 0, scap = 0;
            while (parser->current_token.type != TOKEN_CASE && parser->current_token.type != TOKEN_DEFAULT &&
                   parser->current_token.type != TOKEN_RIGHT_BRACE && parser->current_token.type != TOKEN_EOF) {
                ASTNode* st = parser_parse_statement(parser);
                if (!st) {
                    if (parser->current_token.type != TOKEN_EOF && parser->current_token.type != TOKEN_RIGHT_BRACE &&
                        parser->current_token.type != TOKEN_CASE && parser->current_token.type != TOKEN_DEFAULT) {
                        parser_advance(parser);
                    }
                    continue;
                }
                if (!parser_reserve_node_array(parser, &stmts, &scap, sc + 1, cline, ccol)) {
                    ast_destroy_node(value);
                    goto cleanup;
                }
                stmts[sc++] = st;
            }
            ASTNode* clause = KrtParserCreateNode(parser, AST_CASE_CLAUSE, cline, ccol);
            clause->data.case_clause.value = value;
            clause->data.case_clause.statements = stmts;
            clause->data.case_clause.statement_count = sc;
            if (!parser_reserve_node_array(parser, &cases, &cap, case_count + 1, cline, ccol)) {
                goto cleanup;
            }
            cases[case_count++] = clause;
        } else if (parser->current_token.type == TOKEN_DEFAULT) {
            if (default_case) {
                parser_report_error(parser, parser->current_token.line, parser->current_token.column,
                                    "duplicate 'default' clause in switch");
                goto cleanup;
            }
            parser_advance(parser);
            if (parser->current_token.type != TOKEN_COLON) {
                parser_report_error(parser, parser->current_token.line, parser->current_token.column,
                                    "expected ':' after 'default'");
                goto cleanup;
            }
            parser_advance(parser);

            ASTNode** stmts = NULL;
            int sc = 0, scap = 0;
            while (parser->current_token.type != TOKEN_CASE && parser->current_token.type != TOKEN_DEFAULT &&
                   parser->current_token.type != TOKEN_RIGHT_BRACE && parser->current_token.type != TOKEN_EOF) {
                ASTNode* st = parser_parse_statement(parser);
                if (!st) {
                    if (parser->current_token.type != TOKEN_EOF && parser->current_token.type != TOKEN_RIGHT_BRACE &&
                        parser->current_token.type != TOKEN_CASE && parser->current_token.type != TOKEN_DEFAULT) {
                        parser_advance(parser);
                    }
                    continue;
                }
                if (!parser_reserve_node_array(parser, &stmts, &scap, sc + 1, line, col)) {
                    goto cleanup;
                }
                stmts[sc++] = st;
            }
            ASTNode* blk = KrtParserCreateNode(parser, AST_BLOCK, line, col);
            blk->data.block.statements = stmts;
            blk->data.block.statement_count = sc;
            default_case = blk;
        } else {
            parser_advance(parser);
        }
    }

    if (parser->current_token.type != TOKEN_RIGHT_BRACE) {
        parser_report_error(parser, parser->current_token.line, parser->current_token.column,
                            "expected '}' to close switch body");
        goto cleanup;
    }
    parser_advance(parser);

    ASTNode* node = KrtParserCreateNode(parser, AST_SWITCH_STATEMENT, line, col);
    node->data.switch_stmt.expression = expr;
    node->data.switch_stmt.cases = cases;
    node->data.switch_stmt.case_count = case_count;
    node->data.switch_stmt.default_case = default_case;
    return node;

cleanup:
    return NULL;
}

ASTNode* parser_parse_do_statement(Parser* parser) {
    int line = parser->current_token.line;
    int col = parser->current_token.column;
    parser_advance(parser);

    ASTNode* body = parser_parse_block_or_statement(parser);
    if (!body) {
        return NULL;
    }

    if (parser->current_token.type != TOKEN_WHILE) {
        parser_report_error(parser, parser->current_token.line, parser->current_token.column,
                            "expected 'while' after 'do' body");
        ast_destroy_node(body);
        return NULL;
    }
    parser_advance(parser);

    if (parser->current_token.type != TOKEN_LEFT_PAREN) {
        parser_report_error(parser, parser->current_token.line, parser->current_token.column,
                            "expected '(' after 'while' in do-while");
        ast_destroy_node(body);
        return NULL;
    }
    parser_advance(parser);

    ASTNode* condition = parser_parse_expression(parser);
    if (!condition) {
        ast_destroy_node(body);
        return NULL;
    }

    if (parser->current_token.type != TOKEN_RIGHT_PAREN) {
        parser_report_error(parser, parser->current_token.line, parser->current_token.column,
                            "expected ')' after do-while condition");
        ast_destroy_node(condition);
        ast_destroy_node(body);
        return NULL;
    }
    parser_advance(parser);

    if (parser->current_token.type == TOKEN_SEMICOLON) {
        parser_advance(parser);
    }

    ASTNode* node = KrtParserCreateNode(parser, AST_DO_WHILE_STATEMENT, line, col);
    node->data.do_while_stmt.body = body;
    node->data.do_while_stmt.condition = condition;
    return node;
}

ASTNode* parser_parse_while_statement(Parser* parser) {
    int line = parser->current_token.line;
    int col = parser->current_token.column;
    parser_advance(parser);

    if (parser->current_token.type != TOKEN_LEFT_PAREN) {
        return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                             "expected '(' after 'while'");
    }
    parser_advance(parser);

    ASTNode* condition = parser_parse_expression(parser);
    if (!condition) {
        return NULL;
    }

    if (parser->current_token.type != TOKEN_RIGHT_PAREN) {
        parser_report_error(parser, parser->current_token.line, parser->current_token.column,
                            "expected ')' after while condition");
        ast_destroy_node(condition);
        return NULL;
    }
    parser_advance(parser);

    ASTNode* body = parser_parse_block_or_statement(parser);
    if (!body) {
        ast_destroy_node(condition);
        return NULL;
    }

    ASTNode* node = KrtParserCreateNode(parser, AST_WHILE_STATEMENT, line, col);
    node->data.while_stmt.condition = condition;
    node->data.while_stmt.body = body;
    return node;
}

ASTNode* parser_parse_for_statement(Parser* parser) {
    int line = parser->current_token.line;
    int col = parser->current_token.column;
    parser_advance(parser);

    if (parser->current_token.type != TOKEN_LEFT_PAREN) {
        return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                             "expected '(' after 'for'");
    }
    parser_advance(parser);

    ASTNode* init = NULL;
    if (parser->current_token.type != TOKEN_SEMICOLON) {
        KrtTokenType t = parser->current_token.type;
        bool looks_decl = (t >= TOKEN_INT2 && t <= TOKEN_VOID) || t == TOKEN_TYPE_STRING;
        if (looks_decl) {
            init = parser_parse_variable_declaration_with_type(parser);
            if (!init) {
                return NULL;
            }
        } else {
            init = parser_parse_statement(parser);
            if (!init) {
                return NULL;
            }
        }
    }
    if (parser->current_token.type == TOKEN_SEMICOLON) {
        parser_advance(parser);
    }

    ASTNode* condition = NULL;
    if (parser->current_token.type != TOKEN_SEMICOLON) {
        condition = parser_parse_expression(parser);
        if (!condition) {
            if (init) {
                ast_destroy_node(init);
            }
            return NULL;
        }
    }
    if (parser->current_token.type != TOKEN_SEMICOLON) {
        parser_report_error(parser, parser->current_token.line, parser->current_token.column,
                            "expected ';' after for condition");
        if (init) {
            ast_destroy_node(init);
        }
        if (condition) {
            ast_destroy_node(condition);
        }
        return NULL;
    }
    parser_advance(parser);

    ASTNode* increment = NULL;
    if (parser->current_token.type != TOKEN_RIGHT_PAREN) {
        increment = parser_parse_expression(parser);
        if (!increment) {
            if (init) {
                ast_destroy_node(init);
            }
            if (condition) {
                ast_destroy_node(condition);
            }
            return NULL;
        }
        if (parser->current_token.type == TOKEN_ASSIGN || KrtTokenIsCompoundAssignment(parser->current_token.type)) {
            ASTNode* asg = parser_parse_assignment_from_left(parser, increment);
            if (!asg) {
                if (init) {
                    ast_destroy_node(init);
                }
                if (condition) {
                    ast_destroy_node(condition);
                }
                return NULL;
            }
            increment = asg;
        }
    }
    if (parser->current_token.type != TOKEN_RIGHT_PAREN) {
        parser_report_error(parser, parser->current_token.line, parser->current_token.column,
                            "expected ')' after for clauses");
        if (init) {
            ast_destroy_node(init);
        }
        if (condition) {
            ast_destroy_node(condition);
        }
        if (increment) {
            ast_destroy_node(increment);
        }
        return NULL;
    }
    parser_advance(parser);

    ASTNode* body = parser_parse_block(parser);
    if (!body) {
        if (init) {
            ast_destroy_node(init);
        }
        if (condition) {
            ast_destroy_node(condition);
        }
        if (increment) {
            ast_destroy_node(increment);
        }
        return NULL;
    }

    ASTNode* node = KrtParserCreateNode(parser, AST_FOR_STATEMENT, line, col);
    node->data.for_stmt.init = init;
    node->data.for_stmt.condition = condition;
    node->data.for_stmt.increment = increment;
    node->data.for_stmt.body = body;
    return node;
}

ASTNode* parser_parse_foreach_statement(Parser* parser) {
    int line = parser->current_token.line;
    int col = parser->current_token.column;
    parser_advance(parser);

    if (parser->current_token.type != TOKEN_LEFT_PAREN) {
        return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                             "expected '(' after 'foreach'");
    }
    parser_advance(parser);

    KrtTokenType t = parser->current_token.type;
    if (t == TOKEN_VAR || t == TOKEN_LET || t == TOKEN_AUTO) {
        parser_advance(parser);
    } else if (parser_is_type_keyword(t) || t == TOKEN_FN) {
        KrtSourceType element_type = {0};
        if (!KrtParseSourceType(parser, &element_type)) {
            return NULL;
        }
    } else if (t == TOKEN_IDENTIFIER) {
        Token next = lexer_peek_token(parser->lexer);
        bool type_follows = next.type == TOKEN_IDENTIFIER || next.type == TOKEN_LESS || next.type == TOKEN_DOT ||
                            next.type == TOKEN_MULTIPLY || next.type == TOKEN_POWER || next.type == TOKEN_QUESTION ||
                            next.type == TOKEN_LEFT_BRACKET;
        token_free(&next);
        if (type_follows) {
            KrtSourceType element_type = {0};
            if (!KrtParseSourceType(parser, &element_type)) {
                return NULL;
            }
        }
    }

    if (parser->current_token.type != TOKEN_IDENTIFIER) {
        return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                             "expected foreach variable name");
    }
    char* var_name = KrtParserStrdup(parser, parser->current_token.value);
    if (!var_name) {
        return NULL;
    }
    parser_advance(parser);

    if (parser->current_token.type != TOKEN_IN) {
        return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                             "expected 'in' after foreach variable");
    }
    parser_advance(parser);

    ASTNode* iterable = parser_parse_expression(parser);
    if (!iterable) {
        return NULL;
    }

    if (parser->current_token.type != TOKEN_RIGHT_PAREN) {
        return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                             "expected ')' after foreach iterable");
    }
    parser_advance(parser);

    ASTNode* body = parser_parse_block_or_statement(parser);
    if (!body) {
        return NULL;
    }

    ASTNode* node = KrtParserCreateNode(parser, AST_FOREACH_STATEMENT, line, col);
    node->data.foreach_stmt.var_name = var_name;
    node->data.foreach_stmt.iterable = iterable;
    node->data.foreach_stmt.body = body;
    return node;
}

ASTNode* parser_parse_block(Parser* parser) {
    int line = parser->current_token.line;
    int col = parser->current_token.column;

    if (parser->current_token.type != TOKEN_LEFT_BRACE) {
        return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                             "expected '{' to start block");
    }
    parser_advance(parser);

    ASTNode** statements = NULL;
    int count = 0, capacity = 0;

    int consecutive_errors = 0;

    while (parser->current_token.type != TOKEN_RIGHT_BRACE && parser->current_token.type != TOKEN_EOF) {

        if (parser->current_token.type == TOKEN_SEMICOLON) {
            parser_advance(parser);
            consecutive_errors = 0;
            continue;
        }

        if (!parser_reserve_node_array(parser, &statements, &capacity, count + 1, line, col)) {
            return NULL;
        }

        KrtTokenType current_token_before_parse = parser->current_token.type;

        ASTNode* stmt = parser_parse_statement(parser);
        if (stmt) {
            statements[count++] = stmt;
            consecutive_errors = 0;
        } else {
            bool token_advanced = (parser->current_token.type != current_token_before_parse);

            if (!token_advanced) {
                if (parser->current_token.type != TOKEN_EOF && parser->current_token.type != TOKEN_RIGHT_BRACE) {
                    /* Skip the offending token so the block loop can make progress. */
                    parser_advance(parser);
                }

                consecutive_errors++;
            } else {
                consecutive_errors = 0;
            }

            if (consecutive_errors > 10) {
                return NULL;
            }
        }
    }

    if (parser->current_token.type != TOKEN_RIGHT_BRACE) {
        return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                             "expected '}' to close block");
    }
    parser_advance(parser);

    ASTNode* node = KrtParserCreateNode(parser, AST_BLOCK, line, col);
    node->data.block.statements = statements;
    node->data.block.statement_count = count;
    return node;
}

static bool parser_find_value_return(ASTNode* node, void* context) {
    bool* found = context;
    if (*found || node->type == AST_FUNCTION_DECLARATION || node->type == AST_STATIC_FUNCTION_DECLARATION ||
        node->type == AST_ASYNC_FUNCTION || node->type == AST_LAMBDA_EXPRESSION ||
        node->type == AST_CLASS_DECLARATION) {
        return false;
    }
    if (node->type == AST_RETURN_STATEMENT) {
        *found = node->data.return_stmt.value != NULL;
        return false;
    }
    return true;
}

static ASTNode* parser_parse_keyword_function_declaration(Parser* parser) {
    /* A legacy function with a value return has an implicit int64 result. */
    parser->current_token.type = TOKEN_VOID;
    ASTNode* declaration = parser_parse_function_declaration(parser);
    if (declaration && declaration->type == AST_FUNCTION_DECLARATION) {
        declaration->data.function_decl.is_virtual = parser->current_class != NULL;
        bool returns_value = false;
        KrtAstVisit(declaration->data.function_decl.body, parser_find_value_return, &returns_value);
        if (returns_value) {
            declaration->data.function_decl.return_type = TOKEN_INT64;
            declaration->function_type->result.token = TOKEN_INT64;
        }
    }
    return declaration;
}

ASTNode* KrtParserParseThrowStatement(Parser* parser) {
    int line = parser->current_token.line;
    int col = parser->current_token.column;
    parser_advance(parser);

    ASTNode* exception_expr = NULL;
    if (parser->current_token.type != TOKEN_SEMICOLON) {
        exception_expr = parser_parse_expression(parser);
        if (!exception_expr) {
            return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                                 "expected expression after 'throw'");
        }
    }

    if (parser->current_token.type != TOKEN_SEMICOLON) {
        return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                             "expected ';' after 'throw'");
    }
    parser_advance(parser);

    ASTNode* node = KrtParserCreateNode(parser, AST_THROW_STATEMENT, line, col);
    node->data.throw_stmt.exception_expr = exception_expr;
    node->data.throw_stmt.is_rethrow = (exception_expr == NULL);
    return node;
}

ASTNode* KrtParserParseTryStatement(Parser* parser) {
    int line = parser->current_token.line;
    int col = parser->current_token.column;
    parser_advance(parser);

    int errors_before = parser->error_count;
    ASTNode* try_block = parser_parse_block(parser);
    if (!try_block) {
        if (parser->error_count == errors_before) {
            return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                                 "expected block after 'try'");
        }
        return NULL;
    }

    ASTNode** catch_clauses = NULL;
    int catch_count = 0;
    int catch_capacity = 0;
    ASTNode* finally_clause = NULL;

    while (parser->current_token.type == TOKEN_CATCH) {
        int cline = parser->current_token.line;
        int ccol = parser->current_token.column;
        parser_advance(parser);

        if (parser->current_token.type != TOKEN_LEFT_PAREN) {
            return KrtParserFail(parser, cline, ccol, "expected '(' after 'catch'");
        }
        parser_advance(parser);

        char* exception_type = NULL;
        char* exception_var = NULL;
        if (parser->current_token.type == TOKEN_IDENTIFIER || parser_is_type_keyword(parser->current_token.type)) {
            exception_type = KrtParserStrdup(parser, parser->current_token.value);
            parser_advance(parser);
            if (parser->current_token.type == TOKEN_IDENTIFIER) {
                exception_var = KrtParserStrdup(parser, parser->current_token.value);
                parser_advance(parser);
            }
        }
        if (parser->current_token.type != TOKEN_RIGHT_PAREN) {
            return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                                 "expected ')' after catch parameter");
        }
        parser_advance(parser);

        errors_before = parser->error_count;
        ASTNode* catch_block = parser_parse_block(parser);
        if (!catch_block) {
            if (parser->error_count == errors_before) {
                return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                                     "expected block after catch parameter");
            }
            return NULL;
        }

        ASTNode* clause = KrtParserCreateNode(parser, AST_CATCH_CLAUSE, cline, ccol);
        clause->data.catch_clause.exception_type = exception_type;
        clause->data.catch_clause.exception_var = exception_var;
        clause->data.catch_clause.catch_block = catch_block;

        if (!KrtParserReserveNodeArray(parser, &catch_clauses, &catch_capacity, catch_count + 1, cline, ccol)) {
            return NULL;
        }
        catch_clauses[catch_count++] = clause;
    }

    if (parser->current_token.type == TOKEN_FINALLY) {
        int fline = parser->current_token.line;
        int fcol = parser->current_token.column;
        parser_advance(parser);
        errors_before = parser->error_count;
        ASTNode* finally_block = parser_parse_block(parser);
        if (!finally_block) {
            if (parser->error_count == errors_before) {
                return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                                     "expected block after 'finally'");
            }
            return NULL;
        }
        finally_clause = KrtParserCreateNode(parser, AST_FINALLY_CLAUSE, fline, fcol);
        finally_clause->data.finally_clause.finally_block = finally_block;
    }

    ASTNode* node = KrtParserCreateNode(parser, AST_TRY_STATEMENT, line, col);
    node->data.try_stmt.try_block = try_block;
    node->data.try_stmt.catch_clauses = catch_clauses;
    node->data.try_stmt.catch_clause_count = catch_count;
    node->data.try_stmt.finally_clause = finally_clause;
    return node;
}

/* Distinguish a function returning T[] from a T[] variable declaration. */
static ASTNode* parser_parse_array_type_declaration(Parser* parser) {
    KrtLexerState saved;
    KrtLexerSaveState(parser->lexer, &saved);
    Token scan = lexer_next_token(parser->lexer);
    token_free(&scan);
    scan = lexer_next_token(parser->lexer);
    while (scan.type == TOKEN_RIGHT_BRACKET) {
        token_free(&scan);
        scan = lexer_next_token(parser->lexer);
        if (scan.type != TOKEN_LEFT_BRACKET) {
            break;
        }
        token_free(&scan);
        scan = lexer_next_token(parser->lexer);
        if (scan.type != TOKEN_RIGHT_BRACKET) {
            break;
        }
        token_free(&scan);
        scan = lexer_next_token(parser->lexer);
    }
    bool named = scan.type == TOKEN_IDENTIFIER || scan.type == TOKEN_OBJECT;
    token_free(&scan);
    scan = lexer_next_token(parser->lexer);
    bool is_function = named && scan.type == TOKEN_LEFT_PAREN;
    token_free(&scan);
    KrtLexerRestoreState(parser->lexer, &saved);
    return is_function ? parser_parse_function_declaration(parser)
                       : parser_parse_variable_declaration_with_type(parser);
}

#define KRT_PARSER_LOOKAHEAD_TOKENS 256

typedef enum {
    KRT_IDENTIFIER_STATEMENT_EXPRESSION,
    KRT_IDENTIFIER_STATEMENT_VARIABLE,
    KRT_IDENTIFIER_STATEMENT_FUNCTION,
} KrtIdentifierStatementKind;

static bool parser_is_legacy_constructor_statement(Parser* parser, ASTNode* stmt) {
    /* Constructor declarations (`public Foo(...) { ... }`) are not parsed as
     * declarations by this parser; keep the legacy silent recovery for a call
     * followed by a block so class bodies still parse. */
    return parser->current_token.type == TOKEN_LEFT_BRACE && stmt && stmt->type == AST_CALL;
}

static ASTNode* parser_parse_expression_statement(Parser* parser) {
    int errors_before = parser->error_count;
    ASTNode* expr = parser_parse_expression(parser);
    if (!expr) {
        return NULL;
    }
    ASTNode* stmt = parser_parse_assignment_from_left(parser, expr);
    if (parser->current_token.type != TOKEN_SEMICOLON) {
        if (!parser_is_legacy_constructor_statement(parser, stmt) && parser->error_count == errors_before) {
            parser_report_error(parser, parser->current_token.line, parser->current_token.column,
                                "expected ';' after expression");
        }
        ast_destroy_node(stmt);
        return NULL;
    }
    parser_advance(parser);
    return stmt;
}

static KrtTokenType parser_next_lookahead_token(Lexer* lexer, int* count) {
    if (*count >= KRT_PARSER_LOOKAHEAD_TOKENS) {
        return TOKEN_EOF;
    }
    Token token = lexer_next_token(lexer);
    KrtTokenType kind = token.type;
    token_free(&token);
    (*count)++;
    return kind;
}

static KrtIdentifierStatementKind parser_classify_identifier_statement(Parser* parser) {
    Lexer* lexer = parser->lexer;
    KrtLexerState saved;
    KrtLexerSaveState(lexer, &saved);

    KrtIdentifierStatementKind result = KRT_IDENTIFIER_STATEMENT_EXPRESSION;
    int lookahead_count = 0;
    KrtTokenType kind = parser_next_lookahead_token(lexer, &lookahead_count);

    for (;;) {
        if (kind == TOKEN_LESS) {
            int depth = 0;
            do {
                if (kind == TOKEN_LESS) {
                    depth++;
                } else if (kind == TOKEN_GREATER) {
                    depth--;
                } else if (kind == TOKEN_RSHIFT) {
                    depth -= 2;
                } else if (kind == TOKEN_EOF || kind == TOKEN_SEMICOLON) {
                    goto finish;
                }
                if (depth < 0) {
                    goto finish;
                }
                kind = parser_next_lookahead_token(lexer, &lookahead_count);
            } while (depth > 0);
            continue;
        }
        if (kind == TOKEN_DOT) {
            kind = parser_next_lookahead_token(lexer, &lookahead_count);
            if (kind != TOKEN_IDENTIFIER) {
                goto finish;
            }
            kind = parser_next_lookahead_token(lexer, &lookahead_count);
            continue;
        }
        break;
    }

    bool pointer_declaration = false;
    while (kind == TOKEN_MULTIPLY || kind == TOKEN_POWER || kind == TOKEN_QUESTION) {
        pointer_declaration = true;
        kind = parser_next_lookahead_token(lexer, &lookahead_count);
    }
    if (kind == TOKEN_LEFT_BRACKET) {
        kind = parser_next_lookahead_token(lexer, &lookahead_count);
        if (kind == TOKEN_RIGHT_BRACKET) {
            result = KRT_IDENTIFIER_STATEMENT_VARIABLE;
            for (;;) {
                kind = parser_next_lookahead_token(lexer, &lookahead_count);
                if (kind != TOKEN_LEFT_BRACKET) {
                    break;
                }
                kind = parser_next_lookahead_token(lexer, &lookahead_count);
                if (kind != TOKEN_RIGHT_BRACKET) {
                    goto finish;
                }
            }
            if (kind == TOKEN_IDENTIFIER || kind == TOKEN_OBJECT) {
                kind = parser_next_lookahead_token(lexer, &lookahead_count);
                if (kind == TOKEN_LEFT_PAREN) {
                    result = KRT_IDENTIFIER_STATEMENT_FUNCTION;
                }
            }
        }
        goto finish;
    }
    if (kind != TOKEN_IDENTIFIER && kind != TOKEN_OBJECT) {
        goto finish;
    }
    kind = parser_next_lookahead_token(lexer, &lookahead_count);
    if (kind == TOKEN_LEFT_PAREN) {
        result = KRT_IDENTIFIER_STATEMENT_FUNCTION;
    } else if (!pointer_declaration) {
        result = KRT_IDENTIFIER_STATEMENT_VARIABLE;
    } else if (kind == TOKEN_SEMICOLON || kind == TOKEN_ASSIGN || kind == TOKEN_LEFT_BRACKET) {
        result = KRT_IDENTIFIER_STATEMENT_VARIABLE;
    }

finish:
    KrtLexerRestoreState(lexer, &saved);
    return result;
}

static ASTNode* parser_parse_using_directive(Parser* parser, int line, int col) {
    char** path_parts = NULL;
    int path_count = 0;
    int capacity = 0;
    char* alias = NULL;

    bool has_alias = false;
    if (parser->current_token.type == TOKEN_IDENTIFIER) {
        ParserLookahead look;
        parser_lookahead_begin(parser, &look);
        parser_lookahead_advance(&look);
        has_alias = look.current == TOKEN_ASSIGN;
        parser_lookahead_end(&look);
    }
    if (has_alias) {
        alias = KrtParserStrdup(parser, parser->current_token.value);
        parser_advance(parser);
        parser_advance(parser);
    }

    if (parser->current_token.type != TOKEN_IDENTIFIER) {
        parser_report_error(parser, parser->current_token.line, parser->current_token.column,
                            "expected namespace after 'using'");
        return NULL;
    }

    if (!parser_reserve_string_array(parser, &path_parts, &capacity, 1, line, col)) {
        return NULL;
    }
    path_parts[path_count++] = KrtParserStrdup(parser, parser->current_token.value);
    parser_advance(parser);

    while (parser->current_token.type == TOKEN_DOT) {
        parser_advance(parser);
        if (parser->current_token.type == TOKEN_IDENTIFIER) {
            if (!parser_reserve_string_array(parser, &path_parts, &capacity, path_count + 1, line, col)) {
                return NULL;
            }
            path_parts[path_count++] = KrtParserStrdup(parser, parser->current_token.value);
            parser_advance(parser);
        } else if ((parser->current_token.type == TOKEN_MULTIPLY || parser->current_token.type == TOKEN_POWER)) {
            parser_advance(parser);
            if (!parser_reserve_string_array(parser, &path_parts, &capacity, path_count + 1, line, col)) {
                return NULL;
            }
            path_parts[path_count++] = KrtParserStrdup(parser, "*");
            break;
        } else {
            parser_report_error(parser, parser->current_token.line, parser->current_token.column,
                                "expected identifier after '.' in using directive");
            return NULL;
        }
    }

    if (parser->current_token.type != TOKEN_SEMICOLON) {
        parser_report_error(parser, parser->current_token.line, parser->current_token.column,
                            "expected ';' after using directive");
        return NULL;
    }
    parser_advance(parser);

    ASTNode* node = KrtParserCreateNode(parser, AST_USING_DIRECTIVE, line, col);
    node->data.using_directive.alias = alias;
    node->data.using_directive.namespace_path = path_parts;
    node->data.using_directive.path_length = path_count;
    node->data.using_directive.is_alias = alias ? 1 : 0;
    return node;
}

ASTNode* parser_parse_statement(Parser* parser) {
    Token token = parser->current_token;

    switch (token.type) {
    case TOKEN_UNSAFE: {
        ASTNode* node = KRT_PARSER_CREATE_NODE(AST_UNSAFE_CALL, token.line, token.column);
        node->data.unsafe_call.is_block = 1;
        parser_advance(parser);
        if (parser->current_token.type != TOKEN_LEFT_PAREN) {
            goto unsafe_error;
        }
        parser_advance(parser);
        if (parser->current_token.type != TOKEN_USING) {
            goto unsafe_error;
        }
        parser_advance(parser);
        int capacity = 4;
        node->data.unsafe_call.permissions = KrtParserAlloc(parser, capacity * sizeof(char*));
        for (;;) {
            char permission[1024];
            size_t length = 0;
            for (;;) {
                if (parser->current_token.type != TOKEN_IDENTIFIER) {
                    goto unsafe_error;
                }
                size_t part = strlen(parser->current_token.value);
                if (length + part + 2 > sizeof(permission)) {
                    goto unsafe_error;
                }
                memcpy(permission + length, parser->current_token.value, part);
                length += part;
                parser_advance(parser);
                if (parser->current_token.type != TOKEN_DOT) {
                    break;
                }
                permission[length++] = '.';
                parser_advance(parser);
            }
            permission[length] = 0;
            int n = node->data.unsafe_call.permission_count;
            if (n == capacity) {
                capacity *= 2;
                char** names = KrtParserAlloc(parser, capacity * sizeof(char*));
                memcpy(names, node->data.unsafe_call.permissions, n * sizeof(char*));
                node->data.unsafe_call.permissions = names;
            }
            node->data.unsafe_call.permissions[n] = KRT_PARSER_STRDUP(permission);
            node->data.unsafe_call.permission_count++;
            if (parser->current_token.type != TOKEN_COMMA) {
                break;
            }
            parser_advance(parser);
        }
        if (parser->current_token.type != TOKEN_SEMICOLON) {
            goto unsafe_error;
        }
        parser_advance(parser);
        if (parser->current_token.type != TOKEN_RIGHT_PAREN) {
            goto unsafe_error;
        }
        parser_advance(parser);
        if (parser->current_token.type != TOKEN_LEFT_BRACE) {
            goto unsafe_error;
        }
        int errors_before = parser->error_count;
        node->data.unsafe_call.expression = parser_parse_block(parser);
        if (!node->data.unsafe_call.expression) {
            if (parser->error_count == errors_before) {
                goto unsafe_error;
            }
            return NULL;
        }
        return node;
    unsafe_error:
        parser_report_error(parser, token.line, token.column, "expected unsafe(using namespace, ...;) { ... }");
        return NULL;
    }
    case TOKEN_POINT: {
        int line = token.line;
        int col = token.column;
        parser_advance(parser);

        ASTNode* body = parser_parse_block(parser);
        if (!body) {
            return NULL;
        }

        ASTNode* node = KrtParserCreateNode(parser, AST_POINT_BLOCK, line, col);
        node->data.point_block.body = body;
        return node;
    }

    case TOKEN_VAR:
    case TOKEN_LET: {
        Token v1 = lexer_peek_token(parser->lexer);
        Token v2 = (v1.type == TOKEN_IDENTIFIER) ? lexer_peek_nth_token(parser->lexer, 2) : (Token){0};
        int is_inferred =
            (v1.type == TOKEN_IDENTIFIER) && (v2.type == TOKEN_ASSIGN || v2.type == TOKEN_COLON ||
                                              v2.type == TOKEN_SEMICOLON || v2.type == TOKEN_LEFT_BRACKET);
        token_free(&v1);
        token_free(&v2);
        if (is_inferred) {
            return parser_parse_type_inferred_declaration(parser);
        }
        return parser_parse_variable_declaration(parser);
    }

    case TOKEN_IF:
        return parser_parse_if_statement(parser);

    case TOKEN_WHILE:
        return parser_parse_while_statement(parser);

    case TOKEN_DO:
        return parser_parse_do_statement(parser);

    case TOKEN_SWITCH:
        return parser_parse_switch_statement(parser);

    case TOKEN_FOR:
        return parser_parse_for_statement(parser);

    case TOKEN_FOREACH:
        return parser_parse_foreach_statement(parser);

    case TOKEN_RETURN:
        return parser_parse_return_statement(parser);

    case TOKEN_DELETE: {
        parser_advance(parser);
        ASTNode* value = parser_parse_expression(parser);
        if (!value || parser->current_token.type != TOKEN_SEMICOLON) {
            return KrtParserFail(parser, token.line, token.column, "expected delete expression followed by ';'");
        }
        parser_advance(parser);
        ASTNode* node = KRT_PARSER_CREATE_NODE(AST_DELETE_STATEMENT, token.line, token.column);
        node->data.delete_stmt.value = value;
        return node;
    }

    case TOKEN_BREAK: {
        int line = parser->current_token.line;
        int col = parser->current_token.column;
        parser_advance(parser);
        if (parser->current_token.type != TOKEN_SEMICOLON) {
            return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                                 "expected ';' after 'break'");
        }
        parser_advance(parser);

        ASTNode* node = KrtParserCreateNode(parser, AST_BREAK_STATEMENT, line, col);
        return node;
    }

    case TOKEN_CONTINUE: {
        int line = parser->current_token.line;
        int col = parser->current_token.column;
        parser_advance(parser);
        if (parser->current_token.type != TOKEN_SEMICOLON) {
            return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                                 "expected ';' after 'continue'");
        }
        parser_advance(parser);

        ASTNode* node = KrtParserCreateNode(parser, AST_CONTINUE_STATEMENT, line, col);
        return node;
    }

    case TOKEN_PRINT:
        return parser_parse_print_statement(parser);

    case TOKEN_LEFT_BRACE:
        return parser_parse_block(parser);

    case TOKEN_NAMESPACE: {
        ASTNode* ns = parser_parse_namespace_declaration(parser);
        return ns;
    }

    case TOKEN_ENUM:
        return parser_parse_enum(parser);

    case TOKEN_TRY:
        return KrtParserParseTryStatement(parser);

    case TOKEN_THROW:
        return KrtParserParseThrowStatement(parser);

    case TOKEN_ASYNC:
    case TOKEN_TEMPLATE:
    case TOKEN_YIELD:
    case TOKEN_LOCK:
    case TOKEN_MATCH:
    case TOKEN_WITH:
    case TOKEN_WHEN:
        parser_report_error(parser, token.line, token.column, "'%s' is not supported by this compiler",
                            token.value ? token.value : "keyword");
        return NULL;

    case TOKEN_CLASS:
    case TOKEN_STRUCT:
    case TOKEN_INTERFACE:
        return parser_parse_class_declaration(parser);

    case TOKEN_PUBLIC:
    case TOKEN_PRIVATE:
    case TOKEN_PROTECTED:
    case TOKEN_VIRTUAL:
    case TOKEN_OVERRIDE:
    case TOKEN_ABSTRACT:
    case TOKEN_STATIC:
    case TOKEN_CONST:
    case TOKEN_EXTERN:
        return parser_parse_declaration_with_modifiers(parser);

    case TOKEN_FIXED: {
        int line = parser->current_token.line;
        int col = parser->current_token.column;
        parser_advance(parser);
        if (parser->current_token.type != TOKEN_LEFT_PAREN) {
            return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                                 "expected '(' after 'fixed'");
        }
        parser_advance(parser);
        KrtSourceType declared = {0};
        char* variable_name = NULL;
        if (parser_fixed_declaration_ahead(parser)) {
            if (!KrtParseSourceType(parser, &declared)) {
                return NULL;
            }
            if (parser->current_token.type != TOKEN_IDENTIFIER && parser->current_token.type != TOKEN_OBJECT) {
                return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                                     "expected fixed variable name");
            }
            variable_name = KrtParserStrdup(parser, parser->current_token.value);
            parser_advance(parser);
            if (parser->current_token.type != TOKEN_ASSIGN) {
                return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                                     "expected '=' after fixed variable name");
            }
            parser_advance(parser);
        }
        ASTNode* value = parser_parse_expression(parser);
        if (!value) {
            return NULL;
        }
        if (parser->current_token.type != TOKEN_RIGHT_PAREN) {
            ast_destroy_node(value);
            return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                                 "expected ')' after fixed expression");
        }
        parser_advance(parser);
        ASTNode* body = parser_parse_block_or_statement(parser);
        if (!body) {
            ast_destroy_node(value);
            return NULL;
        }
        ASTNode* node = KrtParserCreateNode(parser, AST_FIXED_STATEMENT, line, col);
        node->data.fixed_statement.variable_name = variable_name;
        node->data.fixed_statement.expression = value;
        node->data.fixed_statement.body = body;
        if (variable_name) {
            node->declared_type = declared;
        }
        return node;
    }
    case TOKEN_USING: {
        int line = parser->current_token.line;
        int col = parser->current_token.column;
        parser_advance(parser);
        return parser_parse_using_directive(parser, line, col);
    }

    case TOKEN_VOID:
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
    case TOKEN_IDENTIFIER: {
        if (token.type == TOKEN_IDENTIFIER) {
            KrtIdentifierStatementKind kind = parser_classify_identifier_statement(parser);
            if (kind == KRT_IDENTIFIER_STATEMENT_FUNCTION) {
                return parser_parse_function_declaration(parser);
            }
            if (kind == KRT_IDENTIFIER_STATEMENT_VARIABLE) {
                return parser_parse_variable_declaration_with_type(parser);
            }
            return parser_parse_expression_statement(parser);
        }

        Token next_token = lexer_peek_token(parser->lexer);
        if (next_token.type == TOKEN_IDENTIFIER || next_token.type == TOKEN_OBJECT) {
            Token third_token = lexer_peek_nth_token(parser->lexer, 2);
            bool is_function = third_token.type == TOKEN_LEFT_PAREN;
            token_free(&next_token);
            token_free(&third_token);
            return is_function ? parser_parse_function_declaration(parser)
                               : parser_parse_variable_declaration_with_type(parser);
        }
        if (next_token.type == TOKEN_LEFT_BRACKET) {
            token_free(&next_token);
            return parser_parse_array_type_declaration(parser);
        }
        if (next_token.type == TOKEN_MULTIPLY || next_token.type == TOKEN_POWER) {
            KrtLexerState saved;
            KrtLexerSaveState(parser->lexer, &saved);
            Token scan = lexer_next_token(parser->lexer);
            token_free(&scan);
            scan = lexer_next_token(parser->lexer);
            while (scan.type == TOKEN_MULTIPLY || scan.type == TOKEN_POWER || scan.type == TOKEN_QUESTION) {
                token_free(&scan);
                scan = lexer_next_token(parser->lexer);
            }
            bool is_function = scan.type == TOKEN_IDENTIFIER;
            token_free(&scan);
            if (is_function) {
                scan = lexer_next_token(parser->lexer);
                is_function = scan.type == TOKEN_LEFT_PAREN;
                token_free(&scan);
            }
            KrtLexerRestoreState(parser->lexer, &saved);
            token_free(&next_token);
            return is_function ? parser_parse_function_declaration(parser)
                               : parser_parse_variable_declaration_with_type(parser);
        }
        token_free(&next_token);
        return parser_parse_expression_statement(parser);
    }

    case TOKEN_DELEGATE: {
        int line = parser->current_token.line;
        int col = parser->current_token.column;
        parser_advance(parser);
        KrtTokenType return_type = parser->current_token.type;
        if (!parser_is_delegate_type_token(return_type)) {
            return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                                 "expected return type after 'delegate'");
        }
        parser_advance(parser);
        if (parser->current_token.type != TOKEN_IDENTIFIER) {
            return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                                 "expected delegate name");
        }
        char* name = KrtParserStrdup(parser, parser->current_token.value);
        parser_advance(parser);
        if (parser->current_token.type != TOKEN_LEFT_PAREN) {
            return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                                 "expected '(' after delegate name");
        }
        parser_advance(parser);

        int capacity = 4;
        int count = 0;
        char** params = (char**)KrtParserAlloc(parser, (size_t)capacity * sizeof(char*));
        KrtTokenType* param_types = (KrtTokenType*)KrtParserAlloc(parser, (size_t)capacity * sizeof(KrtTokenType));
        while (parser->current_token.type != TOKEN_RIGHT_PAREN && parser->current_token.type != TOKEN_EOF) {
            KrtTokenType param_type = parser->current_token.type;
            if (!parser_is_delegate_type_token(param_type)) {
                return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                                     "expected parameter type in delegate");
            }
            parser_advance(parser);
            char* param_name = NULL;
            if (parser->current_token.type == TOKEN_IDENTIFIER) {
                param_name = KrtParserStrdup(parser, parser->current_token.value);
                parser_advance(parser);
            }
            if (count >= capacity) {
                int grown_capacity = capacity * 2;
                char** grown_params = (char**)KrtParserAlloc(parser, (size_t)grown_capacity * sizeof(char*));
                KrtTokenType* grown_types =
                    (KrtTokenType*)KrtParserAlloc(parser, (size_t)grown_capacity * sizeof(KrtTokenType));
                memcpy(grown_params, params, (size_t)count * sizeof(char*));
                memcpy(grown_types, param_types, (size_t)count * sizeof(KrtTokenType));
                params = grown_params;
                param_types = grown_types;
                capacity = grown_capacity;
            }
            params[count] = param_name;
            param_types[count] = param_type;
            count++;
            if (parser->current_token.type == TOKEN_COMMA) {
                parser_advance(parser);
                continue;
            }
            break;
        }
        if (parser->current_token.type != TOKEN_RIGHT_PAREN) {
            return KrtParserFail(parser, parser->current_token.line, parser->current_token.column,
                                 "expected ')' after delegate parameters");
        }
        parser_advance(parser);
        if (parser->current_token.type == TOKEN_SEMICOLON) {
            parser_advance(parser);
        }
        ASTNode* node = KrtParserCreateNode(parser, AST_DELEGATE_DECLARATION, line, col);
        node->data.delegate_decl.name = name;
        node->data.delegate_decl.return_type = return_type;
        node->data.delegate_decl.parameters = params;
        node->data.delegate_decl.parameter_types = param_types;
        node->data.delegate_decl.parameter_count = count;
        return node;
    }
    case TOKEN_FUNCTION: {
        Token f_next = lexer_peek_token(parser->lexer);
        Token f_n2 = (f_next.type == TOKEN_IDENTIFIER) ? lexer_peek_nth_token(parser->lexer, 2) : (Token){0};
        int is_keyword_fn = f_next.type == TOKEN_IDENTIFIER && f_n2.type == TOKEN_LEFT_PAREN;
        token_free(&f_next);
        token_free(&f_n2);
        if (is_keyword_fn) {
            return parser_parse_keyword_function_declaration(parser);
        }
        return parser_parse_type_inferred_declaration(parser);
    }

    default: {
        /* EOF and unknown tokens end the statement without a node; the caller reports the error. */
        if (parser->current_token.type == TOKEN_EOF || parser->current_token.type == TOKEN_UNKNOWN) {
            return NULL;
        }

        int errors_before = parser->error_count;
        ASTNode* expr = parser_parse_expression(parser);
        if (!expr) {
            if (parser->current_token.type != TOKEN_EOF) {
                parser_advance(parser);
            }
            return NULL;
        }
        ASTNode* stmt = parser_parse_assignment_from_left(parser, expr);
        if (parser->current_token.type != TOKEN_SEMICOLON) {
            if (!parser_is_legacy_constructor_statement(parser, stmt) && parser->error_count == errors_before) {
                parser_report_error(parser, parser->current_token.line, parser->current_token.column,
                                    "expected ';' after expression");
            }
            ast_destroy_node(stmt);
            return NULL;
        }
        parser_advance(parser);
        return stmt;
    }
    }
}
