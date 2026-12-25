#include "lexer.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "error.h"

static int unget_buf = -1;
static int (*get_char_cb)(void) = NULL;
static int current_line = 1;

static char* lexeme = NULL;
#define LEXEME_BUF_SIZE 256
static int lexeme_len = 0;

void lexer_init(int (*getchar_cb)(void)) {
  get_char_cb = getchar_cb;
  unget_buf = -1;
  current_line = 1;
  if (!lexeme) lexeme = (char*)malloc(LEXEME_BUF_SIZE);
  if (!lexeme) compiler_error("Error: Out of memory\n");
}

void lexer_cleanup(void) {
  if (lexeme) {
    free(lexeme);
    lexeme = NULL;
  }
}

static char peek() {
  if (unget_buf == -1) {
    unget_buf = get_char_cb();
  }
  if (unget_buf == EOF) return '\0';
  return (char)unget_buf;
}

static char advance() {
  int c;
  if (unget_buf != -1) {
    c = unget_buf;
    unget_buf = -1;
  } else {
    c = get_char_cb();
  }
  if (c == '\n') current_line++;
  if (c == EOF) return '\0';
  return (char)c;
}

static void lexeme_clear() {
  lexeme_len = 0;
  lexeme[0] = '\0';
}

static void lexeme_append(char c) {
  if (lexeme_len >= LEXEME_BUF_SIZE - 1) {
    compiler_error(
        "Lexer error at line %d: token longer than %d characters\n",
        current_line, LEXEME_BUF_SIZE - 1
    );
  }
  lexeme[lexeme_len++] = c;
  lexeme[lexeme_len] = '\0';
}

// Reads one character of a char/string literal body, decoding escapes:
// \n \r \t \a \b \f \v \\ \' \" \? \xHH and octal \ooo (incl. \0).
static int lex_literal_char(void) {
  char c = advance();
  if (c != '\\') return (unsigned char)c;
  char e = advance();
  switch (e) {
    case 'n':
      return '\n';
    case 'r':
      return '\r';
    case 't':
      return '\t';
    case 'a':
      return 7;
    case 'b':
      return 8;
    case 'f':
      return 12;
    case 'v':
      return 11;
    case '\\':
    case '\'':
    case '"':
    case '?':
      return (unsigned char)e;
    case 'x': {
      int v = 0;
      int digits = 0;
      while (isxdigit((unsigned char)peek())) {
        char h = advance();
        v = v * 16 + (isdigit((unsigned char)h) ? h - '0'
                                                : tolower((unsigned char)h) - 'a' + 10);
        if (++digits > 2) break;
      }
      if (digits == 0 || digits > 2) {
        compiler_error(
            "Lexer error at line %d: \\x escape needs 1-2 hex digits\n",
            current_line
        );
      }
      return v;
    }
    default:
      if (e >= '0' && e <= '7') {
        int v = e - '0';
        for (int i = 0; i < 2 && peek() >= '0' && peek() <= '7'; i++) {
          v = v * 8 + (advance() - '0');
        }
        if (v > 255) {
          compiler_error(
              "Lexer error at line %d: octal escape out of range\n",
              current_line
          );
        }
        return v;
      }
      compiler_error(
          "Lexer error at line %d: unknown escape sequence '\\%c'\n",
          current_line, e ? e : '0'
      );
  }
}

static Token make_token(TokenType type, const char* text, int length) {
  Token token;
  token.type = type;
  token.text = text;
  token.int_val = 0;
  token.line = current_line;
  token.length = length;
  return token;
}

static Token make_number_token(int32_t val, int length) {
  Token token = make_token(TOK_NUMBER, NULL, length);
  token.int_val = val;
  return token;
}

static Token check_keyword_or_id(const char* text, int length) {
  if (length == 3 && strncmp(text, "int", 3) == 0)
    return make_token(TOK_INT, text, length);
  if (length == 4 && strncmp(text, "void", 4) == 0)
    return make_token(TOK_VOID, text, length);
  if (length == 6 && strncmp(text, "return", 6) == 0)
    return make_token(TOK_RETURN, text, length);
  if (length == 2 && strncmp(text, "if", 2) == 0)
    return make_token(TOK_IF, text, length);
  if (length == 4 && strncmp(text, "else", 4) == 0)
    return make_token(TOK_ELSE, text, length);
  if (length == 5 && strncmp(text, "while", 5) == 0)
    return make_token(TOK_WHILE, text, length);
  if (length == 3 && strncmp(text, "for", 3) == 0)
    return make_token(TOK_FOR, text, length);
  if (length == 6 && strncmp(text, "struct", 6) == 0)
    return make_token(TOK_STRUCT, text, length);
  if (length == 7 && strncmp(text, "uint8_t", 7) == 0)
    return make_token(TOK_UINT8_T, text, length);
  if (length == 8 && strncmp(text, "uint16_t", 8) == 0)
    return make_token(TOK_UINT16_T, text, length);
  if (length == 7 && strncmp(text, "__asm__", 7) == 0)
    return make_token(TOK_ASM, text, length);
  if (length == 8 && strncmp(text, "volatile", 8) == 0)
    return make_token(TOK_VOLATILE, text, length);

  return make_token(TOK_IDENTIFIER, text, length);
}

Token lexer_next_token(void) {
  while (1) {
    // skip whitespace
    while (isspace((unsigned char)peek())) {
      advance();
    }

    lexeme_clear();
    char c = peek();

    if (c == '\0') {
      return make_token(TOK_EOF, NULL, 0);
    }

    if (c == '/') {
      advance();  // consume /
      if (peek() == '/') {
        // Line comment
        while (peek() != '\n' && peek() != '\0') {
          advance();
        }
        continue;
      } else if (peek() == '*') {
        // Block comment
        advance();  // skip *
        while (peek() != '\0') {
          if (peek() == '*') {
            advance();
            if (peek() == '/') {
              advance();  // skip /
              break;
            }
          } else {
            advance();
          }
        }
        continue;
      } else {
        // Just a slash
        lexeme_append('/');
        return make_token(TOK_SLASH, lexeme, 1);
      }
    }
    break;
  }

  char c = advance();
  lexeme_append(c);

  if (isalpha((unsigned char)c) || c == '_') {
    while (isalnum((unsigned char)peek()) || peek() == '_') {
      lexeme_append(advance());
    }
    return check_keyword_or_id(lexeme, lexeme_len);
  }

  if (isdigit((unsigned char)c)) {
    int base = 10;
    if (c == '0' && (peek() == 'x' || peek() == 'X')) {
      base = 16;
      lexeme_append(advance());  // x/X
      while (isxdigit((unsigned char)peek())) lexeme_append(advance());
      if (lexeme_len == 2) {
        compiler_error(
            "Lexer error at line %d: hex literal has no digits\n", current_line
        );
      }
    } else {
      if (c == '0') base = 8;
      while (isdigit((unsigned char)peek())) lexeme_append(advance());
    }
    // strtoul (not strtol) so values >= 0x80000000 don't clamp on AVR's
    // 32-bit long; a leftover char means e.g. '8' in an octal literal.
    char* end = NULL;
    unsigned long v = strtoul(lexeme, &end, base);
    if (*end != '\0') {
      compiler_error(
          "Lexer error at line %d: invalid digit '%c' in literal '%s'\n",
          current_line, *end, lexeme
      );
    }
    while (peek() == 'u' || peek() == 'U' || peek() == 'l' || peek() == 'L') {
      advance();
    }
    if (isalnum((unsigned char)peek()) || peek() == '_') {
      compiler_error(
          "Lexer error at line %d: invalid suffix '%c' on literal '%s'\n",
          current_line, peek(), lexeme
      );
    }
    return make_number_token((int32_t)v, lexeme_len);
  }

  if (c == '\'') {
    if (peek() == '\'' || peek() == '\n' || peek() == '\0') {
      compiler_error(
          "Lexer error at line %d: empty or unterminated char literal\n",
          current_line
      );
    }
    int char_val = lex_literal_char();
    if (peek() != '\'') {
      compiler_error(
          "Lexer error at line %d: unterminated or multi-character char "
          "literal\n",
          current_line
      );
    }
    advance();  // closing quote
    return make_number_token(char_val, 1);
  }

  if (c == '"') {
    lexeme_clear();  // Drop the opening quote
    while (peek() != '"') {
      if (peek() == '\n' || peek() == '\0') {
        compiler_error(
            "Lexer error at line %d: unterminated string literal\n",
            current_line
        );
      }
      lexeme_append((char)lex_literal_char());
    }
    advance();  // closing quote
    return make_token(TOK_STRING, lexeme, lexeme_len);
  }

  switch (c) {
    case '+':
      if (peek() == '+') {
        lexeme_append(advance());
        return make_token(TOK_INC, lexeme, 2);
      }
      return make_token(TOK_PLUS, lexeme, 1);
    case '-':
      if (peek() == '-') {
        lexeme_append(advance());
        return make_token(TOK_DEC, lexeme, 2);
      }
      return make_token(TOK_MINUS, lexeme, 1);
    case '*':
      return make_token(TOK_STAR, lexeme, 1);
    case '=':
      if (peek() == '=') {
        lexeme_append(advance());
        return make_token(TOK_EQ, lexeme, 2);
      }
      return make_token(TOK_ASSIGN, lexeme, 1);
    case '!':
      if (peek() == '=') {
        lexeme_append(advance());
        return make_token(TOK_NEQ, lexeme, 2);
      }
      return make_token(TOK_NOT, lexeme, 1);
    case '<':
      if (peek() == '<') {
        lexeme_append(advance());
        return make_token(TOK_LSHIFT, lexeme, 2);
      }
      if (peek() == '=') {
        lexeme_append(advance());
        return make_token(TOK_LE, lexeme, 2);
      }
      return make_token(TOK_LT, lexeme, 1);
    case '>':
      if (peek() == '>') {
        lexeme_append(advance());
        return make_token(TOK_RSHIFT, lexeme, 2);
      }
      if (peek() == '=') {
        lexeme_append(advance());
        return make_token(TOK_GE, lexeme, 2);
      }
      return make_token(TOK_GT, lexeme, 1);
    case '&':
      if (peek() == '&') {
        lexeme_append(advance());
        return make_token(TOK_LOG_AND, lexeme, 2);
      }
      return make_token(TOK_AMP, lexeme, 1);
    case '|':
      if (peek() == '|') {
        lexeme_append(advance());
        return make_token(TOK_LOG_OR, lexeme, 2);
      }
      return make_token(TOK_BIT_OR, lexeme, 1);
    case '^':
      return make_token(TOK_BIT_XOR, lexeme, 1);
    case ';':
      return make_token(TOK_SEMICOLON, lexeme, 1);
    case ':':
      return make_token(TOK_COLON, lexeme, 1);
    case ',':
      return make_token(TOK_COMMA, lexeme, 1);
    case '(':
      return make_token(TOK_LPAREN, lexeme, 1);
    case ')':
      return make_token(TOK_RPAREN, lexeme, 1);
    case '{':
      return make_token(TOK_LBRACE, lexeme, 1);
    case '}':
      return make_token(TOK_RBRACE, lexeme, 1);
    case '[':
      return make_token(TOK_LBRACKET, lexeme, 1);
    case ']':
      return make_token(TOK_RBRACKET, lexeme, 1);
    case '.':
      return make_token(TOK_DOT, lexeme, 1);
  }

  return make_token(TOK_ERROR, lexeme, 1);
}

const char* lexer_token_type_name(TokenType type) {
  switch (type) {
    case TOK_EOF:
      return "EOF";
    case TOK_IDENTIFIER:
      return "IDENTIFIER";
    case TOK_NUMBER:
      return "NUMBER";
    case TOK_INT:
      return "INT";
    case TOK_VOID:
      return "VOID";
    case TOK_RETURN:
      return "RETURN";
    case TOK_IF:
      return "IF";
    case TOK_ELSE:
      return "ELSE";
    case TOK_WHILE:
      return "WHILE";
    case TOK_FOR:
      return "FOR";
    case TOK_STRUCT:
      return "STRUCT";
    case TOK_UINT8_T:
      return "UINT8_T";
    case TOK_UINT16_T:
      return "UINT16_T";
    case TOK_ASM:
      return "ASM";
    case TOK_VOLATILE:
      return "VOLATILE";
    case TOK_STRING:
      return "STRING";
    case TOK_PLUS:
      return "PLUS";
    case TOK_MINUS:
      return "MINUS";
    case TOK_STAR:
      return "STAR";
    case TOK_SLASH:
      return "SLASH";
    case TOK_ASSIGN:
      return "ASSIGN";
    case TOK_EQ:
      return "EQ";
    case TOK_NEQ:
      return "NEQ";
    case TOK_LT:
      return "LT";
    case TOK_GT:
      return "GT";
    case TOK_LE:
      return "LE";
    case TOK_GE:
      return "GE";
    case TOK_LSHIFT:
      return "LSHIFT";
    case TOK_RSHIFT:
      return "RSHIFT";
    case TOK_AMP:
      return "AMP";
    case TOK_BIT_OR:
      return "BIT_OR";
    case TOK_BIT_XOR:
      return "BIT_XOR";
    case TOK_LOG_AND:
      return "LOG_AND";
    case TOK_LOG_OR:
      return "LOG_OR";
    case TOK_NOT:
      return "NOT";
    case TOK_INC:
      return "INC";
    case TOK_DEC:
      return "DEC";
    case TOK_SEMICOLON:
      return "SEMICOLON";
    case TOK_COLON:
      return "COLON";
    case TOK_COMMA:
      return "COMMA";
    case TOK_LPAREN:
      return "LPAREN";
    case TOK_RPAREN:
      return "RPAREN";
    case TOK_LBRACE:
      return "LBRACE";
    case TOK_RBRACE:
      return "RBRACE";
    case TOK_LBRACKET:
      return "LBRACKET";
    case TOK_RBRACKET:
      return "RBRACKET";
    case TOK_DOT:
      return "DOT";
    case TOK_ERROR:
      return "ERROR";
    default:
      return "UNKNOWN";
  }
}
