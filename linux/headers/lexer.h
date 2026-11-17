#ifndef LEXER_H
#define LEXER_H

#include "token.h"

typedef struct {
    char* source;
    int current_pos;
    char current_char;
    int line;
    int column;
} Lexer;

Lexer* init_lexer(char* source);
void lexer_advance(Lexer* lexer);
char lexer_peek(Lexer* lexer);
void lexer_skip_whitespace(Lexer* lexer);
Token* init_token(TokenType type, char* value, int line, int column);
Token* init_token_static(TokenType type, const char* value, int line, int column);
void token_free(Token* token);
void token_pool_cleanup(void);
Token* lexer_get_next_token(Lexer* lexer);

#endif // LEXER_H
