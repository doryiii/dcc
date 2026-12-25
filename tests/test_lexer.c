#include <stdio.h>
#include <string.h>

#include "error.h"
#include "lexer.h"

static const char* test_src;
static int test_getchar() {
  return *test_src ? (unsigned char)*test_src++ : EOF;
}

int test_lexer_basic() {
  const char* source = "int main() { return 1; }";
  test_src = source;
  lexer_init(test_getchar);

  TokenType expected[] = {TOK_INT,    TOK_IDENTIFIER, TOK_LPAREN, TOK_RPAREN,
                          TOK_LBRACE, TOK_RETURN,     TOK_NUMBER, TOK_SEMICOLON,
                          TOK_RBRACE, TOK_EOF};

  for (int i = 0; i < 10; i++) {
    Token t = lexer_next_token();
    if (t.type != expected[i]) {
      fprintf(
          stderr, "FAIL: test_lexer_basic index %d: expected %s, got %s\n", i,
          lexer_token_type_name(expected[i]), lexer_token_type_name(t.type)
      );
      lexer_cleanup();
      return 1;
    }
  }
  lexer_cleanup();
  printf("PASS: test_lexer_basic\n");
  return 0;
}

int test_lexer_operators() {
  const char* source =
      "+ - * / = == != < > <= >= << >> & | ^ && || ! ++ -- . [ ]";
  test_src = source;
  lexer_init(test_getchar);

  TokenType expected[] = {TOK_PLUS,    TOK_MINUS,  TOK_STAR,     TOK_SLASH,
                          TOK_ASSIGN,  TOK_EQ,     TOK_NEQ,      TOK_LT,
                          TOK_GT,      TOK_LE,     TOK_GE,       TOK_LSHIFT,
                          TOK_RSHIFT,  TOK_AMP,    TOK_BIT_OR,   TOK_BIT_XOR,
                          TOK_LOG_AND, TOK_LOG_OR, TOK_NOT,      TOK_INC,
                          TOK_DEC,     TOK_DOT,    TOK_LBRACKET, TOK_RBRACKET,
                          TOK_EOF};

  for (int i = 0; i < 25; i++) {
    Token t = lexer_next_token();
    if (t.type != expected[i]) {
      fprintf(
          stderr, "FAIL: test_lexer_operators index %d: expected %s, got %s\n",
          i, lexer_token_type_name(expected[i]), lexer_token_type_name(t.type)
      );
      lexer_cleanup();
      return 1;
    }
  }
  lexer_cleanup();
  printf("PASS: test_lexer_operators\n");
  return 0;
}

int test_lexer_char_literal() {
  const char* source = "uint8_t a = 'a'; '\\n'";
  test_src = source;
  lexer_init(test_getchar);

  TokenType expected[] = {TOK_UINT8_T,   TOK_IDENTIFIER, TOK_ASSIGN, TOK_NUMBER,
                          TOK_SEMICOLON, TOK_NUMBER,     TOK_EOF};

  for (int i = 0; i < 7; i++) {
    Token t = lexer_next_token();
    if (t.type != expected[i]) {
      fprintf(
          stderr,
          "FAIL: test_lexer_char_literal index %d: expected %s, got %s\n", i,
          lexer_token_type_name(expected[i]), lexer_token_type_name(t.type)
      );
      lexer_cleanup();
      return 1;
    }
    if (i == 3 && t.int_val != 'a') {
      fprintf(stderr, "FAIL: expected 'a' == 97, got %d\n", (int)t.int_val);
      lexer_cleanup();
      return 1;
    }
    if (i == 5 && t.int_val != '\n') {
      fprintf(stderr, "FAIL: expected '\\n' == 10, got %d\n", (int)t.int_val);
      lexer_cleanup();
      return 1;
    }
  }
  lexer_cleanup();
  printf("PASS: test_lexer_char_literal\n");
  return 0;
}

int test_lexer_asm() {
  const char* source = "__asm__(\"nop\" : :); volatile uint8_t x;";
  test_src = source;
  lexer_init(test_getchar);

  TokenType expected[] = {TOK_ASM,        TOK_LPAREN,    TOK_STRING,
                          TOK_COLON,      TOK_COLON,     TOK_RPAREN,
                          TOK_SEMICOLON,  TOK_VOLATILE,  TOK_UINT8_T,
                          TOK_IDENTIFIER, TOK_SEMICOLON, TOK_EOF};

  for (int i = 0; i < 12; i++) {
    Token t = lexer_next_token();
    if (t.type != expected[i]) {
      fprintf(
          stderr, "FAIL: test_lexer_asm index %d: expected %s, got %s\n", i,
          lexer_token_type_name(expected[i]), lexer_token_type_name(t.type)
      );
      lexer_cleanup();
      return 1;
    }
  }
  lexer_cleanup();
  printf("PASS: test_lexer_asm\n");
  return 0;
}

int test_lexer_number_values() {
  const char* source = "0 42 0x1234 65535 foo_bar";
  test_src = source;
  lexer_init(test_getchar);

  int32_t expected_nums[] = {0, 42, 0x1234, 65535};
  for (int i = 0; i < 4; i++) {
    Token t = lexer_next_token();
    if (t.type != TOK_NUMBER || t.int_val != expected_nums[i]) {
      fprintf(
          stderr, "FAIL: test_lexer_number_values[%d]: got type=%s val=%ld\n",
          i, lexer_token_type_name(t.type), (long)t.int_val
      );
      lexer_cleanup();
      return 1;
    }
  }
  Token id = lexer_next_token();
  if (id.type != TOK_IDENTIFIER || strcmp(id.text, "foo_bar") != 0) {
    fprintf(stderr, "FAIL: test_lexer_number_values id mismatch\n");
    lexer_cleanup();
    return 1;
  }
  lexer_cleanup();
  printf("PASS: test_lexer_number_values\n");
  return 0;
}

// Lexes all of src; returns 1 if compiler_error() fired. *out_val receives
// the first token's int_val and out_text (if given) the first token's text.
static int lex_all(const char* src, int32_t* out_val, char* out_text) {
  jmp_buf err_buf;
  volatile int failed = 0;
  test_src = src;
  lexer_init(test_getchar);
  compiler_set_error_buf(&err_buf);
  if (setjmp(err_buf) != 0) {
    failed = 1;
  } else {
    Token t = lexer_next_token();
    if (out_val) *out_val = t.int_val;
    if (out_text) strcpy(out_text, t.text ? t.text : "");
    while (t.type != TOK_EOF) t = lexer_next_token();
  }
  compiler_set_error_buf(NULL);
  lexer_cleanup();
  return failed;
}

int test_lexer_literal_edge_cases() {
  struct {
    const char* src;
    int32_t val;
  } good[] = {
      {"'\\x04'", 4},   {"'\\x1b'", 0x1B}, {"'\\033'", 27}, {"'\\0'", 0},
      {"'\\\\'", '\\'}, {"'\\''", '\''},  {"010", 8},      {"0", 0},
      {"0xFFFFFFFF", (int32_t)0xFFFFFFFF}, {"40000U", 40000},  {"1UL", 1},
  };
  for (size_t i = 0; i < sizeof(good) / sizeof(*good); i++) {
    int32_t v = -12345;
    if (lex_all(good[i].src, &v, NULL) || v != good[i].val) {
      fprintf(
          stderr, "FAIL: literal %s: got %ld, want %ld\n", good[i].src,
          (long)v, (long)good[i].val
      );
      return 1;
    }
  }
  const char* bad[] = {
      "08",   "09",  "0x",    "12ab", "''",   "'ab'",       "'a",
      "'\\q'", "\"abc", "\"a\nb\"", "'\\x'", "'\\x123'",
  };
  for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); i++) {
    if (!lex_all(bad[i], NULL, NULL)) {
      fprintf(stderr, "FAIL: expected lexer error for %s\n", bad[i]);
      return 1;
    }
  }
  // String escapes are decoded (\n becomes a real newline for multi-line asm).
  char text[64];
  if (lex_all("\"nop\\n\\tcli \\\"q\\\\\"", NULL, text) ||
      strcmp(text, "nop\n\tcli \"q\\") != 0) {
    fprintf(stderr, "FAIL: string escapes decoded as '%s'\n", text);
    return 1;
  }
  printf("PASS: test_lexer_literal_edge_cases\n");
  return 0;
}

int main() {
  int failed = 0;
  failed += test_lexer_basic();
  failed += test_lexer_operators();
  failed += test_lexer_char_literal();
  failed += test_lexer_asm();
  failed += test_lexer_number_values();
  failed += test_lexer_literal_edge_cases();
  return failed > 0 ? 1 : 0;
}
