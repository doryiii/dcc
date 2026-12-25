#ifndef LEXER_H
#define LEXER_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
  TOK_EOF = 0,

  // Keywords
  TOK_INT,
  TOK_VOID,
  TOK_RETURN,
  TOK_IF,
  TOK_ELSE,
  TOK_WHILE,
  TOK_FOR,
  TOK_STRUCT,
  TOK_UINT8_T,
  TOK_UINT16_T,
  TOK_ASM,
  TOK_VOLATILE,

  // Literals
  TOK_IDENTIFIER,
  TOK_NUMBER,
  TOK_STRING,

  // Operators
  TOK_PLUS,     // +
  TOK_MINUS,    // -
  TOK_STAR,     // *
  TOK_SLASH,    // /
  TOK_ASSIGN,   // =
  TOK_EQ,       // ==
  TOK_NEQ,      // !=
  TOK_LT,       // <
  TOK_GT,       // >
  TOK_LE,       // <=
  TOK_GE,       // >=
  TOK_LSHIFT,   // <<
  TOK_RSHIFT,   // >>
  TOK_AMP,      // &
  TOK_BIT_OR,   // |
  TOK_BIT_XOR,  // ^
  TOK_LOG_AND,  // &&
  TOK_LOG_OR,   // ||
  TOK_NOT,      // !
  TOK_INC,      // ++
  TOK_DEC,      // --

  // Punctuation
  TOK_SEMICOLON,  // ;
  TOK_COLON,      // :
  TOK_COMMA,      // ,
  TOK_LPAREN,     // (
  TOK_RPAREN,     // )
  TOK_LBRACE,     // {
  TOK_RBRACE,     // }
  TOK_LBRACKET,   // [
  TOK_RBRACKET,   // ]
  TOK_DOT,        // .

  // Error
  TOK_ERROR
} TokenType;

typedef struct {
  TokenType type;
  const char* text;  // Valid until next lexer_next_token() / lexer_cleanup()
  int32_t int_val;   // Parsed value for TOK_NUMBER
  int length;
  int line;
} Token;

void lexer_init(int (*getchar_cb)(void));
void lexer_cleanup(void);
Token lexer_next_token(void);
const char* lexer_token_type_name(TokenType type);

#endif
