#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "preprocessor.h"

int test_preprocessor_basic() {
  const char* source = "#define LED_PIN 2\nint x = LED_PIN;";
  const char* expected = "int x = 2;";

  char* result = preprocess(source);
  // Use strstr or manual trim comparison because our preprocessor might leave
  // extra newlines
  if (strstr(result, expected) == NULL) {
    fprintf(
        stderr, "FAIL: test_preprocessor_basic: expected '%s' to be in '%s'\n",
        expected, result
    );
    free(result);
    return 1;
  }
  free(result);
  printf("PASS: test_preprocessor_basic\n");
  return 0;
}

int test_preprocessor_arguments() {
  const char* source =
      "#define SET_BIT(reg, bit) reg |= (1 << bit)\nSET_BIT(PORTC, 2);";
  const char* expected = "PORTC |= (1 << 2);";

  char* result = preprocess(source);
  if (strstr(result, expected) == NULL) {
    fprintf(
        stderr,
        "FAIL: test_preprocessor_arguments: expected '%s' to be in '%s'\n",
        expected, result
    );
    free(result);
    return 1;
  }
  free(result);
  printf("PASS: test_preprocessor_arguments\n");
  return 0;
}

int test_preprocessor_nested() {
  const char* source =
      "#define USART2_RXC_vect __vector_38\n"
      "#define ISR(v) void v(void)\n"
      "ISR(USART2_RXC_vect) {}";
  const char* expected = "void __vector_38(void) {}";

  char* result = preprocess(source);
  if (strstr(result, expected) == NULL) {
    fprintf(
        stderr, "FAIL: test_preprocessor_nested: expected '%s' to be in '%s'\n",
        expected, result
    );
    free(result);
    preprocessor_cleanup();
    return 1;
  }
  free(result);
  preprocessor_cleanup();
  printf("PASS: test_preprocessor_nested\n");
  return 0;
}

int test_preprocessor_comments_and_literals() {
  const char* source =
      "// #define VAL 999\n"
      "/* #define VAL 888 */\n"
      "#define VAL 10 // inline comment must not leak into expansion\n"
      "#define c 777\n"
      "#define MAGIC() /* block */ 0xBEEF // trailing\n"
      "#define WRAP(ch) (ch)\n"
      "int a = VAL + 5;\n"
      "uint8_t ch1 = 'c';\n"
      "uint8_t ch2 = WRAP(')');\n"
      "uint8_t ch3 = WRAP(',');\n"
      "const char* s = \"VAL #define VAL 1\";\n"
      "int m = MAGIC();\n"
      "int MAGIC = 1;\n";

  char* result = preprocess(source);
  const char* required[] = {
      "int a = 10 + 5;",
      "uint8_t ch1 = 'c';",
      "uint8_t ch2 = (')');",
      "uint8_t ch3 = (',');",
      "const char* s = \"VAL #define VAL 1\";",
      "int m = 0xBEEF;",
      "int MAGIC = 1;",
  };
  for (size_t i = 0; i < sizeof(required) / sizeof(required[0]); i++) {
    if (strstr(result, required[i]) == NULL) {
      fprintf(
          stderr,
          "FAIL: test_preprocessor_comments_and_literals: missing '%s' in:\n%s\n",
          required[i], result
      );
      free(result);
      preprocessor_cleanup();
      return 1;
    }
  }
  free(result);
  preprocessor_cleanup();
  printf("PASS: test_preprocessor_comments_and_literals\n");
  return 0;
}

int main() {
  int failed = 0;
  failed += test_preprocessor_basic();
  failed += test_preprocessor_arguments();
  failed += test_preprocessor_nested();
  failed += test_preprocessor_comments_and_literals();
  return failed > 0 ? 1 : 0;
}
