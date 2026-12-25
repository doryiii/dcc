#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "codegen.h"
#include "error.h"
#include "parser.h"
#include "preprocessor.h"

static const char* test_src;
static int test_getchar() {
  return *test_src ? (unsigned char)*test_src++ : EOF;
}

static FILE* out_file;
static void file_emit_cb(const char* line) {
  if (out_file) fprintf(out_file, "%s", line);
}

int test_codegen_main_return() {
  const char* source = "int main(void) { return 42; }";
  test_src = source;
  ASTNode* ast = parse_program(test_getchar);

  char buffer[8192];
  out_file = fmemopen(buffer, sizeof(buffer), "w");
  codegen_set_emit_cb(file_emit_cb);
  codegen(ast);
  fclose(out_file);
  out_file = NULL;

  // Check for r24 ldi with 0x2A (42)
  if (strstr(buffer, "ldi r24, 0x2A") == NULL) {
    fprintf(
        stderr,
        "FAIL: test_codegen_main_return: expected 'ldi r24, 0x2A' in output\n"
    );
    return 1;
  }

  ast_free_node(ast);
  printf("PASS: test_codegen_main_return\n");
  return 0;
}

int test_codegen_struct_access() {
  const char* source =
      "struct S { uint8_t a; uint8_t b; };\n"
      "int main(void) {\n"
      "  (*(struct S*)0x100).b = 5;\n"
      "}";
  test_src = source;
  ASTNode* ast = parse_program(test_getchar);

  char buffer[8192];
  out_file = fmemopen(buffer, sizeof(buffer), "w");
  codegen_set_emit_cb(file_emit_cb);
  codegen(ast);
  fclose(out_file);
  out_file = NULL;

  // Check for adiw r30, 1 (offset of b) and st Z, r24
  if (strstr(buffer, "adiw r30, 1") == NULL) {
    fprintf(
        stderr,
        "FAIL: test_codegen_struct_access: expected offset adiw r30, 1\n"
    );
    return 1;
  }

  ast_free_node(ast);
  printf("PASS: test_codegen_struct_access\n");
  return 0;
}

int test_codegen_if_and_comparisons() {
  const char* source =
      "int main(void) {\n"
      "  uint8_t a = 1;\n"
      "  if (a == 1) { a = 2; }\n"
      "  if (a > 1) { a = 3; }\n"
      "  if (a >= 2) { a = 4; }\n"
      "  if (a < 5) { a = 5; }\n"
      "  if (a <= 5) { a = 6; }\n"
      "  if (a != 0) { a = 7; }\n"
      "}";
  test_src = source;
  ASTNode* ast = parse_program(test_getchar);

  char buffer[8192];
  out_file = fmemopen(buffer, sizeof(buffer), "w");
  codegen_set_emit_cb(file_emit_cb);
  codegen(ast);
  fclose(out_file);
  out_file = NULL;

  if (strstr(buffer, "breq .L") == NULL) {
    fprintf(stderr, "FAIL: test_codegen_if_and_comparisons: expected breq\n");
    return 1;
  }
  if (strstr(buffer, "brlt .L") == NULL) {
    fprintf(stderr, "FAIL: test_codegen_if_and_comparisons: expected brlt\n");
    return 1;
  }
  if (strstr(buffer, "brge .L") == NULL) {
    fprintf(stderr, "FAIL: test_codegen_if_and_comparisons: expected brge\n");
    return 1;
  }
  if (strstr(buffer, "brne .L") == NULL) {
    fprintf(stderr, "FAIL: test_codegen_if_and_comparisons: expected brne\n");
    return 1;
  }

  ast_free_node(ast);
  printf("PASS: test_codegen_if_and_comparisons\n");
  return 0;
}

int test_codegen_not() {
  const char* source =
      "int main(void) {\n"
      "  uint8_t a = 1;\n"
      "  a = !a;\n"
      "}";
  test_src = source;
  ASTNode* ast = parse_program(test_getchar);

  char buffer[8192];
  out_file = fmemopen(buffer, sizeof(buffer), "w");
  codegen_set_emit_cb(file_emit_cb);
  codegen(ast);
  fclose(out_file);
  out_file = NULL;

  if (strstr(buffer, "or r24, r25") == NULL) {
    fprintf(
        stderr, "FAIL: test_codegen_not: expected 'or r24, r25' in output\n"
    );
    return 1;
  }

  ast_free_node(ast);
  printf("PASS: test_codegen_not\n");
  return 0;
}

int test_codegen_long_branch() {
  const char* source =
      "int main(void) {\n"
      "  int x = 256;\n"
      "  if (x) {\n"
      "    x = x + 1; x = x + 1; x = x + 1; x = x + 1;\n"
      "    x = x + 1; x = x + 1; x = x + 1; x = x + 1;\n"
      "  }\n"
      "  return x;\n"
      "}";
  test_src = source;
  ASTNode* ast = parse_program(test_getchar);

  char buffer[8192];
  out_file = fmemopen(buffer, sizeof(buffer), "w");
  codegen_set_emit_cb(file_emit_cb);
  codegen(ast);
  fclose(out_file);
  out_file = NULL;

  if (strstr(buffer, "or r24, r25\n    brne .+2\n    rjmp .L") == NULL) {
    fprintf(
        stderr,
        "FAIL: test_codegen_long_branch: expected 'or r24, r25 / brne .+2 / "
        "rjmp L'\n"
    );
    ast_free_node(ast);
    return 1;
  }

  ast_free_node(ast);
  codegen_cleanup();
  printf("PASS: test_codegen_long_branch\n");
  return 0;
}

int test_codegen_operators() {
  const char* source =
      "int main(void) {\n"
      "  int a = -5;\n"
      "  uint16_t u = 0x8000;\n"
      "  int m = a * 3;\n"
      "  int sr = a >> 1;\n"
      "  uint16_t ur = u >> 1;\n"
      "  int b = (m & 0xFF) | (sr ^ 0x0F);\n"
      "  if (a && (u || b)) { return b; }\n"
      "  return ur;\n"
      "}";
  test_src = source;
  ASTNode* ast = parse_program(test_getchar);

  char buffer[8192];
  out_file = fmemopen(buffer, sizeof(buffer), "w");
  codegen_set_emit_cb(file_emit_cb);
  codegen(ast);
  fclose(out_file);
  out_file = NULL;

  const char* required[] = {
      "com r25\n    neg r24\n    sbci r25, 0xFF",
      "mul r24, r22",
      "asr r25\n    ror r24",
      "lsr r25\n    ror r24",
      "and r24, r22\n    and r25, r23",
      "or r24, r22\n    or r25, r23",
      "eor r24, r22\n    eor r25, r23",
      "breq .+2\n    rjmp .L",
  };
  for (size_t i = 0; i < sizeof(required) / sizeof(required[0]); i++) {
    if (strstr(buffer, required[i]) == NULL) {
      fprintf(
          stderr, "FAIL: test_codegen_operators: missing '%s'\n", required[i]
      );
      ast_free_node(ast);
      return 1;
    }
  }

  ast_free_node(ast);
  codegen_cleanup();
  parser_cleanup();
  ast_free_string_pool();

  // Division should report an unsupported binary operator error
  test_src = "int main(void) { return 10 / 2; }";
  jmp_buf err_buf;
  compiler_set_error_buf(&err_buf);
  int caught = 0;
  if (setjmp(err_buf) != 0) {
    caught = 1;
    codegen_cleanup();
    parser_cleanup();
    ast_free_all();
    ast_free_string_pool();
  } else {
    ASTNode* div_ast = parse_program(test_getchar);
    codegen_set_emit_cb(NULL);
    codegen(div_ast);
    ast_free_node(div_ast);
  }
  compiler_set_error_buf(NULL);
  if (!caught) {
    fprintf(stderr, "FAIL: expected error on unsupported '/' operator\n");
    return 1;
  }

  printf("PASS: test_codegen_operators\n");
  return 0;
}

int test_codegen_unsigned_comparisons() {
  const char* source =
      "int main(void) {\n"
      "  uint16_t u = 40000;\n"
      "  int* p = (int*)0x4000;\n"
      "  if (u < 50000) { u = u + 1; }\n"
      "  if (u >= 40000) { u = u + 1; }\n"
      "  if (p > (int*)0x2000) { return 1; }\n"
      "  return 0;\n"
      "}";
  test_src = source;
  ASTNode* ast = parse_program(test_getchar);

  char buffer[8192];
  out_file = fmemopen(buffer, sizeof(buffer), "w");
  codegen_set_emit_cb(file_emit_cb);
  codegen(ast);
  fclose(out_file);
  out_file = NULL;

  if (strstr(buffer, "brlo .L") == NULL) {
    fprintf(stderr, "FAIL: test_codegen_unsigned_comparisons: expected brlo\n");
    ast_free_node(ast);
    return 1;
  }
  if (strstr(buffer, "brsh .L") == NULL) {
    fprintf(stderr, "FAIL: test_codegen_unsigned_comparisons: expected brsh\n");
    ast_free_node(ast);
    return 1;
  }
  if (strstr(buffer, "brlt .L") != NULL || strstr(buffer, "brge .L") != NULL) {
    fprintf(
        stderr,
        "FAIL: test_codegen_unsigned_comparisons: unexpected signed branch\n"
    );
    ast_free_node(ast);
    return 1;
  }

  ast_free_node(ast);
  codegen_cleanup();
  parser_cleanup();
  ast_free_string_pool();
  printf("PASS: test_codegen_unsigned_comparisons\n");
  return 0;
}

int test_codegen_isr() {
  const char* source =
      "#define USART2_RXC_vect __vector_38\n"
      "#define ISR(v) void v(void)\n"
      "ISR(USART2_RXC_vect) {\n"
      "  uint8_t c = *(uint8_t*)0x0840;\n"
      "  (*(uint8_t*)0x0842) = c;\n"
      "}\n"
      "int main(void) {\n"
      "  __asm__(\"sei\");\n"
      "  while (1);\n"
      "  return 0;\n"
      "}\n";
  char* preprocessed = preprocess(source);
  test_src = preprocessed;
  ASTNode* ast = parse_program(test_getchar);

  char buffer[16384];
  out_file = fmemopen(buffer, sizeof(buffer), "w");
  codegen_set_emit_cb(file_emit_cb);
  codegen(ast);
  fclose(out_file);
  out_file = NULL;

  const char* required[] = {
      "jmp __vector_38\n",
      "__vector_38:\n    push r1\n    push r0\n    in r0, 0x3F ; SREG",
      "out 0x3F, r0 ; SREG\n    pop r0\n    pop r1\n    reti",
  };
  for (size_t i = 0; i < sizeof(required) / sizeof(required[0]); i++) {
    if (strstr(buffer, required[i]) == NULL) {
      fprintf(stderr, "FAIL: test_codegen_isr: missing '%s'\n", required[i]);
      ast_free_node(ast);
      free(preprocessed);
      preprocessor_cleanup();
      return 1;
    }
  }

  ast_free_node(ast);
  free(preprocessed);
  preprocessor_cleanup();
  codegen_cleanup();
  parser_cleanup();
  ast_free_string_pool();
  printf("PASS: test_codegen_isr\n");
  return 0;
}

int test_codegen_globals() {
  const char* source =
      "#define USART2_RXC_vect __vector_38\n"
      "#define ISR(v) void v(void)\n"
      "struct Pair { uint8_t a; uint16_t b; };\n"
      "volatile uint8_t rx_ready;\n"
      "int counter = 0x1234;\n"
      "int* counter_ptr = &counter;\n"
      "struct Pair pair;\n"
      "ISR(USART2_RXC_vect) {\n"
      "  rx_ready = 1;\n"
      "  counter++;\n"
      "}\n"
      "int main(void) {\n"
      "  pair.b = 99;\n"
      "  while (!rx_ready);\n"
      "  return *counter_ptr + counter;\n"
      "}\n";
  char* preprocessed = preprocess(source);
  test_src = preprocessed;
  ASTNode* ast = parse_program(test_getchar);

  char buffer[16384];
  out_file = fmemopen(buffer, sizeof(buffer), "w");
  codegen_set_emit_cb(file_emit_cb);
  codegen(ast);
  fclose(out_file);
  out_file = NULL;

  const char* required[] = {
      "rx_ready = 0x4000",
      "counter = 0x4001",
      "counter_ptr = 0x4003",
      "pair = 0x4005",
      "__bss_end = 0x4008",
      "lds r24, 0x4000",
      "lds r24, 0x4001\n    lds r25, 0x4002",
      "__global_init:\n    ldi r24, 0x34\n    sts 0x4001, r24\n    ldi r24, "
      "0x12\n    sts 0x4002, r24\n    ldi r24, 0x01\n    sts 0x4003, r24\n    "
      "ldi r24, 0x40\n    sts 0x4004, r24\n    ret",
  };
  for (size_t i = 0; i < sizeof(required) / sizeof(required[0]); i++) {
    if (strstr(buffer, required[i]) == NULL) {
      fprintf(
          stderr, "FAIL: test_codegen_globals: missing '%s'\n", required[i]
      );
      ast_free_node(ast);
      free(preprocessed);
      preprocessor_cleanup();
      return 1;
    }
  }

  ast_free_node(ast);
  free(preprocessed);
  preprocessor_cleanup();
  codegen_cleanup();
  parser_cleanup();
  ast_free_string_pool();
  printf("PASS: test_codegen_globals\n");
  return 0;
}

int test_codegen_calls() {
  const char* source =
      "int helper(int x) { return x + 1; }\n"
      "int caller(int x) { return forward_fn(x) + helper(x); }\n"
      "int forward_fn(int x) { return x * 2; }\n"
      "int main(void) { return caller(3); }\n";
  test_src = source;
  ASTNode* ast = parse_program(test_getchar);

  char buffer[16384];
  out_file = fmemopen(buffer, sizeof(buffer), "w");
  codegen_set_emit_cb(file_emit_cb);
  codegen(ast);
  fclose(out_file);
  out_file = NULL;

  const char* required[] = {
      "    call forward_fn\n",
      "    call helper\n",
      "    call caller\n",
      "    call __global_init\n",
      "    call main\n",
  };
  for (size_t i = 0; i < sizeof(required) / sizeof(required[0]); i++) {
    if (strstr(buffer, required[i]) == NULL) {
      fprintf(stderr, "FAIL: test_codegen_calls: missing '%s'\n", required[i]);
      ast_free_node(ast);
      return 1;
    }
  }
  if (strstr(buffer, "L_get_pc_") != NULL) {
    fprintf(
        stderr, "FAIL: test_codegen_calls: unexpected L_get_pc PIC thunk\n"
    );
    ast_free_node(ast);
    return 1;
  }

  ast_free_node(ast);
  codegen_cleanup();
  parser_cleanup();
  ast_free_string_pool();
  printf("PASS: test_codegen_calls\n");
  return 0;
}

int test_codegen_casts() {
  const char* source =
      "int main(void) {\n"
      "  int x = 0x1234;\n"
      "  *(uint8_t*)0x0400 = 1;\n"
      "  int y = (uint8_t)x + 2;\n"
      "  if ((uint8_t)x == 0x34) { y = y + 1; }\n"
      "  return y;\n"
      "}\n";
  test_src = source;
  ASTNode* ast = parse_program(test_getchar);

  char buffer[16384];
  out_file = fmemopen(buffer, sizeof(buffer), "w");
  codegen_set_emit_cb(file_emit_cb);
  codegen(ast);
  fclose(out_file);
  out_file = NULL;

  // (uint8_t)x must truncate high byte via clr r25 BEFORE adding 2 or comparing
  const char* required[] = {
      "    ldd r24, Y+1\n    ldd r25, Y+2\n    clr r25\n    pop r23\n"
      "    pop r22\n    add r24, r22\n    adc r25, r23\n",
      "    ldd r24, Y+1\n    ldd r25, Y+2\n    clr r25\n    pop r23\n"
      "    pop r22\n    cp r24, r22\n    cpc r25, r23\n",
      "    ldi r24, 0x00\n    ldi r25, 0x04\n    movw r30, r24\n"
      "    pop r25\n    pop r24\n    st Z, r24\n",
  };
  for (size_t i = 0; i < sizeof(required) / sizeof(required[0]); i++) {
    if (strstr(buffer, required[i]) == NULL) {
      fprintf(
          stderr, "FAIL: test_codegen_casts: missing '%s' in:\n%s\n",
          required[i], buffer
      );
      ast_free_node(ast);
      return 1;
    }
  }

  ast_free_node(ast);
  codegen_cleanup();
  parser_cleanup();
  ast_free_string_pool();
  printf("PASS: test_codegen_casts\n");
  return 0;
}

int test_codegen_uint8_exprs() {
  const char* source =
      "uint8_t g = 0;\n"
      "uint8_t trunc_ret(int x) { return x; }\n"
      "int main(void) {\n"
      "  uint8_t* p = &g;\n"
      "  int a = ++(*p);\n"
      "  int b = (g = 0x1234);\n"
      "  return a + b + trunc_ret(0x5678);\n"
      "}\n";
  test_src = source;
  ASTNode* ast = parse_program(test_getchar);

  char buffer[16384];
  out_file = fmemopen(buffer, sizeof(buffer), "w");
  codegen_set_emit_cb(file_emit_cb);
  codegen(ast);
  fclose(out_file);
  out_file = NULL;

  const char* required[] = {
      "    ld r24, Z\n    inc r24\n    st Z, r24\n    clr r25\n",
      "    pop r25\n    pop r24\n    st Z, r24\n    clr r25\n",
      "    ldd r24, Y+1\n    ldd r25, Y+2\n    clr r25\n"
      "    rjmp .L_end_trunc_ret\n",
  };
  for (size_t i = 0; i < sizeof(required) / sizeof(required[0]); i++) {
    if (strstr(buffer, required[i]) == NULL) {
      fprintf(
          stderr, "FAIL: test_codegen_uint8_exprs: missing '%s'\n", required[i]
      );
      ast_free_node(ast);
      return 1;
    }
  }

  ast_free_node(ast);
  codegen_cleanup();
  parser_cleanup();
  ast_free_string_pool();
  printf("PASS: test_codegen_uint8_exprs\n");
  return 0;
}

int test_codegen_void_ptr_param() {
  const char* source =
      "void write_byte(void* dst, uint8_t val) {\n"
      "  *(uint8_t*)dst = val;\n"
      "}\n"
      "void* identity(void* p) { return p; }\n"
      "int main(void) {\n"
      "  uint8_t x = 0;\n"
      "  write_byte(identity(&x), 0x5A);\n"
      "  return x;\n"
      "}\n";
  test_src = source;
  ASTNode* ast = parse_program(test_getchar);

  char buffer[16384];
  out_file = fmemopen(buffer, sizeof(buffer), "w");
  codegen_set_emit_cb(file_emit_cb);
  codegen(ast);
  fclose(out_file);
  out_file = NULL;

  const char* required[] = {
      "write_byte:\n    push r28\n    push r29\n    in r28, 0x3D ; SPL\n"
      "    in r29, 0x3E ; SPH\n    sbiw r28, 3\n",
      "    std Y+1, r24\n    std Y+2, r25\n    std Y+3, r22\n",
      "    call identity\n",
      "    call write_byte\n",
  };
  for (size_t i = 0; i < sizeof(required) / sizeof(required[0]); i++) {
    if (strstr(buffer, required[i]) == NULL) {
      fprintf(
          stderr, "FAIL: test_codegen_void_ptr_param: missing '%s'\n",
          required[i]
      );
      ast_free_node(ast);
      return 1;
    }
  }

  ast_free_node(ast);
  codegen_cleanup();
  parser_cleanup();
  ast_free_string_pool();
  printf("PASS: test_codegen_void_ptr_param\n");
  return 0;
}

int test_codegen_large_offsets() {
  const char* source =
      "struct Big {\n"
      "  uint8_t pad[70];\n"
      "  uint16_t tail;\n"
      "};\n"
      "int main(void) {\n"
      "  struct Big b;\n"
      "  int after = 0x1234;\n"
      "  b.tail = 0xABCD;\n"
      "  return b.tail + after;\n"
      "}\n";
  test_src = source;
  ASTNode* ast = parse_program(test_getchar);

  char buffer[16384];
  out_file = fmemopen(buffer, sizeof(buffer), "w");
  codegen_set_emit_cb(file_emit_cb);
  codegen(ast);
  fclose(out_file);
  out_file = NULL;

  // Big is 72 B + after is 2 B = 74 B frame (0x4A); +74 -> subi 0xB6, sbci 0xFF
  // tail is at member offset +70 (+0x46 -> subi r30, 0xBA; sbci r31, 0xFF)
  // after is at Y+73 (+0x49 -> subi r30, 0xB7; sbci r31, 0xFF)
  const char* required[] = {
      "    subi r28, 0x4A\n    sbci r29, 0x00\n",
      "    subi r30, 0xBA\n    sbci r31, 0xFF\n",
      "    movw r30, r28\n    subi r30, 0xB7\n    sbci r31, 0xFF\n"
      "    ld r24, Z\n    ldd r25, Z+1\n",
      "    subi r28, 0xB6\n    sbci r29, 0xFF\n",
  };
  for (size_t i = 0; i < sizeof(required) / sizeof(required[0]); i++) {
    if (strstr(buffer, required[i]) == NULL) {
      fprintf(
          stderr, "FAIL: test_codegen_large_offsets: missing '%s' in:\n%s\n",
          required[i], buffer
      );
      ast_free_node(ast);
      return 1;
    }
  }

  ast_free_node(ast);
  codegen_cleanup();
  parser_cleanup();
  ast_free_string_pool();
  printf("PASS: test_codegen_large_offsets\n");
  return 0;
}

int test_codegen_arrays_and_ptr_arith() {
  const char* source =
      "struct Pair { uint8_t a; uint16_t b; };\n"
      "int g_arr[4] = {10, 20, 0, 40};\n"
      "int* g_p = &g_arr[2];\n"
      "int sum_arr(int arr[], int n) {\n"
      "  return arr[n];\n"
      "}\n"
      "int main(void) {\n"
      "  int loc[3];\n"
      "  struct Pair pairs[2];\n"
      "  int* p = loc;\n"
      "  p++;\n"
      "  loc[2] = 0x1234;\n"
      "  pairs[1].b = 0x5678;\n"
      "  return sum_arr(g_arr, p - loc);\n"
      "}\n";
  test_src = source;
  ASTNode* ast = parse_program(test_getchar);

  char buffer[16384];
  out_file = fmemopen(buffer, sizeof(buffer), "w");
  codegen_set_emit_cb(file_emit_cb);
  codegen(ast);
  fclose(out_file);
  out_file = NULL;

  // Verify:
  // - g_arr occupies 8 bytes (0x4000..0x4007), g_p at 0x4008 initialized to
  //   &g_arr[2] = 0x4004
  // - 2-byte pointer scaling uses lsl r22; rol r23
  // - p++ on int* steps by 2 (adiw r24, 2)
  // - 3-byte struct Pair scaling uses ldi r20, 0x03 ... mul
  // - p - loc divides byte diff by 2 (asr r25; ror r24)
  const char* required[] = {
      "g_arr = 0x4000",
      "g_p = 0x4008",
      "__bss_end = 0x400A",
      "    ldi r24, 0x04\n    sts 0x4008, r24\n    ldi r24, 0x40\n"
      "    sts 0x4009, r24\n",
      "    lsl r22\n    rol r23\n    add r24, r22\n    adc r25, r23\n",
      "    adiw r24, 2\n",
      "    ldi r20, 0x03\n    ldi r21, 0x00\n    mul r22, r20\n",
      "    sub r24, r22\n    sbc r25, r23\n    asr r25\n    ror r24\n",
  };
  for (size_t i = 0; i < sizeof(required) / sizeof(required[0]); i++) {
    if (strstr(buffer, required[i]) == NULL) {
      fprintf(
          stderr,
          "FAIL: test_codegen_arrays_and_ptr_arith: missing '%s' in:\n%s\n",
          required[i], buffer
      );
      ast_free_node(ast);
      return 1;
    }
  }

  ast_free_node(ast);
  codegen_cleanup();
  parser_cleanup();
  ast_free_string_pool();
  printf("PASS: test_codegen_arrays_and_ptr_arith\n");
  return 0;
}

int test_codegen_block_scoping() {
  // Two sibling 40-byte arrays + two consecutive `for (uint8_t i = ...)` loops
  // + inner variable shadowing outer `int x` with `uint8_t x`:
  // Total stack frame must reuse slots -> 2 (x) + max(40, 40, 1, 1, 1) = 42 B!
  const char* source =
      "int main(void) {\n"
      "  int x = 0x1234;\n"
      "  { uint8_t buf1[40]; buf1[0] = 1; }\n"
      "  { uint8_t buf2[40]; buf2[0] = 2; }\n"
      "  {\n"
      "    uint8_t x = 0x55;\n"
      "    x++;\n"
      "  }\n"
      "  for (uint8_t i = 0; i < 3; i++) { x++; }\n"
      "  for (uint8_t i = 0; i < 2; i++) { x++; }\n"
      "  return x;\n"
      "}\n";
  test_src = source;
  ASTNode* ast = parse_program(test_getchar);

  char buffer[16384];
  out_file = fmemopen(buffer, sizeof(buffer), "w");
  codegen_set_emit_cb(file_emit_cb);
  codegen(ast);
  fclose(out_file);
  out_file = NULL;

  // Frame size is 42 (sbiw r28, 42) rather than 2 + 40 + 40 + 1 + 1 + 1 = 85!
  // And final `return x` loads 2-byte outer `x` from Y+1..Y+2.
  const char* required[] = {
      "    sbiw r28, 42\n",
      "    ldd r24, Y+1\n    ldd r25, Y+2\n    rjmp .L_end_main\n",
  };
  for (size_t i = 0; i < sizeof(required) / sizeof(required[0]); i++) {
    if (strstr(buffer, required[i]) == NULL) {
      fprintf(
          stderr, "FAIL: test_codegen_block_scoping: missing '%s' in:\n%s\n",
          required[i], buffer
      );
      ast_free_node(ast);
      return 1;
    }
  }
  ast_free_node(ast);
  codegen_cleanup();
  parser_cleanup();
  ast_free_string_pool();

  // Also verify duplicate declaration in the SAME scope is rejected
  const char* dup_src = "int main(int a) { int a = 1; return a; }\n";
  test_src = dup_src;
  ASTNode* dup_ast = parse_program(test_getchar);
  jmp_buf err_buf;
  compiler_set_error_buf(&err_buf);
  int caught_dup = 0;
  if (setjmp(err_buf) != 0) {
    caught_dup = 1;
    codegen_cleanup();
    parser_cleanup();
    ast_free_all();
    ast_free_string_pool();
  } else {
    codegen(dup_ast);
  }
  compiler_set_error_buf(NULL);
  if (!caught_dup) {
    fprintf(stderr, "FAIL: expected error on duplicate local in same scope\n");
    return 1;
  }

  printf("PASS: test_codegen_block_scoping\n");
  return 0;
}

// Compiles src into buf. Returns 1 if the parser/codegen raised
// compiler_error(), 0 on success. Always resets compiler state afterwards.
static int compile_src(const char* src, char* buf, size_t n) {
  jmp_buf err_buf;
  volatile int failed = 0;
  memset(buf, 0, n);
  test_src = src;
  out_file = fmemopen(buf, n, "w");
  codegen_set_emit_cb(file_emit_cb);
  compiler_set_error_buf(&err_buf);
  if (setjmp(err_buf) != 0) {
    failed = 1;
  } else {
    codegen(parse_program(test_getchar));
  }
  compiler_set_error_buf(NULL);
  fclose(out_file);
  out_file = NULL;
  codegen_cleanup();
  parser_cleanup();
  ast_free_all();
  ast_free_string_pool();
  return failed;
}

static int expect_asm(
    const char* name, const char* src, const char* const* required, size_t n
) {
  static char buf[32768];
  if (compile_src(src, buf, sizeof(buf))) {
    fprintf(stderr, "FAIL: %s: unexpected compile error\n", name);
    return 1;
  }
  for (size_t i = 0; i < n; i++) {
    if (strstr(buf, required[i]) == NULL) {
      fprintf(
          stderr, "FAIL: %s: missing '%s' in:\n%s\n", name, required[i], buf
      );
      return 1;
    }
  }
  return 0;
}

static int expect_error(
    const char* name, const char* src
) {
  static char buf[32768];
  if (!compile_src(src, buf, sizeof(buf))) {
    fprintf(stderr, "FAIL: %s: expected compile error for:\n%s\n", name, src);
    return 1;
  }
  return 0;
}

#define EXPECT_ASM(name, src, ...)                                  \
  do {                                                              \
    const char* const req_[] = {__VA_ARGS__};                       \
    if (expect_asm(name, src, req_, sizeof(req_) / sizeof(*req_)))  \
      return 1;                                                     \
  } while (0)

#define EXPECT_ERROR(name, src) \
  do {                          \
    if (expect_error(name, src)) return 1; \
  } while (0)

int test_codegen_unsigned_rshift() {
  // Composite unsigned expressions and >= 0x8000 literals shift in zeros.
  EXPECT_ASM(
      "unsigned_rshift",
      "uint16_t f(uint16_t u) { return (u & 0xF000) >> 12; }\n"
      "uint16_t g(uint16_t u) { return (u + 1) >> 4; }\n"
      "int h(void) { return 0x8000 >> 4; }\n",
      "lsr r25"
  );
  static char buf[32768];
  compile_src(
      "uint16_t f(uint16_t u) { return (u & 0xF000) >> 12; }\n"
      "uint16_t g(uint16_t u) { return (u + 1) >> 4; }\n"
      "int h(void) { return 0x8000 >> 4; }\n",
      buf, sizeof(buf)
  );
  if (strstr(buf, "asr r25")) {
    fprintf(stderr, "FAIL: unsigned_rshift: unexpected asr in:\n%s\n", buf);
    return 1;
  }
  // Signed int still uses an arithmetic shift.
  EXPECT_ASM(
      "signed_rshift", "int f(int s) { return (s + 1) >> 1; }\n", "asr r25"
  );
  printf("PASS: test_codegen_unsigned_rshift\n");
  return 0;
}

int test_codegen_lvalue_validation() {
  const char* pair = "struct P { uint8_t a; uint16_t b; };\n";
  char src[512];
  const char* bad_bodies[] = {
      "int main(void) { int a = 1; int b = 2; (a + b) = 1; return 0; }\n",
      "int main(void) { int* p = &5; return 0; }\n",
      "int main(void) { undeclared = 1; return 0; }\n",
      "struct P g; int main(void) { g.typo = 1; return 0; }\n",
      "int main(void) { struct P* q; q.b = 5; return 0; }\n",
      "struct P x; struct P y; int main(void) { x = y; return 0; }\n",
      "struct P x; int main(void) { struct P* q = &x; *q = *q; return 0; }\n",
      "struct P x; struct P f(void) { return x; }\n",
      "void f(void) { return 1; }\n",
  };
  for (size_t i = 0; i < sizeof(bad_bodies) / sizeof(*bad_bodies); i++) {
    snprintf(src, sizeof(src), "%s%s", pair, bad_bodies[i]);
    EXPECT_ERROR("lvalue_validation", src);
  }
  // Valid member writes through (*p) and on globals still compile.
  EXPECT_ASM(
      "lvalue_validation",
      "struct P { uint8_t a; uint16_t b; };\n"
      "struct P g;\n"
      "int main(void) { struct P* q = &g; (*q).b = 5; g.b = 6; return 0; }\n",
      "    adiw r30, 1\n"
  );
  printf("PASS: test_codegen_lvalue_validation\n");
  return 0;
}

int test_codegen_call_and_addr_types() {
  // Pointer-returning calls load/store full 2-byte ints.
  EXPECT_ASM(
      "call_types",
      "int g;\n"
      "int* get_ptr(void) { return &g; }\n"
      "int main(void) { *get_ptr() = 0x1234; return *get_ptr(); }\n",
      "    call get_ptr\n    movw r30, r24\n    pop r25\n    pop r24\n"
      "    st Z, r24\n    std Z+1, r25\n",
      "    call get_ptr\n    movw r30, r24\n    ld r24, Z\n    ldd r25, Z+1\n"
  );
  // get()[3] scales the index by sizeof(int); uint16_t returns compare
  // unsigned; a prototype makes later-defined functions typed too.
  EXPECT_ASM(
      "call_types",
      "int* fwd(int);\n"
      "uint16_t get_u16(void) { return 40000; }\n"
      "int main(void) { return fwd(0)[3] + (get_u16() > 1000); }\n"
      "int arr[4];\n"
      "int* fwd(int unused) { return arr; }\n",
      "    lsl r22\n    rol r23\n", "brlo"
  );
  // &arr[1] + 1 scales, &arr[3] - &arr[0] divides by the element size.
  EXPECT_ASM(
      "addr_types",
      "int arr[4];\n"
      "int main(void) { int* p = &arr[1] + 1; return &arr[3] - &arr[0]; }\n",
      "    lsl r22\n    rol r23\n", "    asr r25\n    ror r24\n"
  );
  EXPECT_ERROR(
      "call_arg_count",
      "int f(int a) { return a; }\nint main(void) { return f(1, 2); }\n"
  );
  EXPECT_ERROR(
      "func_redefinition",
      "int f(void) { return 1; }\nint f(void) { return 2; }\n"
  );
  EXPECT_ERROR(
      "proto_mismatch", "int f(int a);\nint f(int a, int b) { return a; }\n"
  );
  printf("PASS: test_codegen_call_and_addr_types\n");
  return 0;
}

int test_codegen_size_limits() {
  // Sizes that would wrap a 16-bit AVR int must be rejected, not truncated.
  EXPECT_ERROR("size_limits", "uint8_t a[16385];\n");
  EXPECT_ERROR("size_limits", "uint8_t a[65537];\n");
  EXPECT_ERROR("size_limits", "int a[10000];\n");
  EXPECT_ERROR(
      "size_limits", "struct S { uint8_t a[16384]; uint8_t b; };\nstruct S s;\n"
  );
  EXPECT_ERROR(
      "size_limits",
      "int main(void) { uint8_t a[16000]; uint8_t b[1000]; return 0; }\n"
  );
  EXPECT_ASM("size_limits", "uint8_t a[8000];\nuint8_t b;\n", "b = 0x5F40\n");
  printf("PASS: test_codegen_size_limits\n");
  return 0;
}

int test_codegen_struct_errors_and_isr_saves() {
  EXPECT_ERROR(
      "struct_errors",
      "struct S { uint8_t a; };\nstruct S { uint8_t b; };\n"
  );
  EXPECT_ERROR("struct_errors", "struct S { uint8_t a; uint16_t a; };\n");
  EXPECT_ERROR("struct_errors", "struct S { uint8_t a; struct S self; };\n");
  EXPECT_ERROR("struct_errors", "struct E { };\n");
  // After a struct error, the next compile starts clean (no leaked defs).
  EXPECT_ASM(
      "struct_errors", "struct S { uint8_t a; uint16_t b; };\nstruct S s;\n",
      "s = 0x4000\n"
  );
  // ISRs preserve r8..r15 (args 6..9 of an interrupted call).
  EXPECT_ASM(
      "isr_saves", "void __vector_6(void) { }\n",
      "    push r8\n", "    push r15\n", "    pop r15\n", "    pop r8\n"
  );
  printf("PASS: test_codegen_struct_errors_and_isr_saves\n");
  return 0;
}

int test_codegen_multiline_asm() {
  EXPECT_ASM(
      "multiline_asm",
      "int main(void) { __asm__(\"cli\\n\\tnop\\n\\tsei\"); return 0; }\n",
      "    cli\n    nop\n    sei\n"
  );
  printf("PASS: test_codegen_multiline_asm\n");
  return 0;
}

int main() {
  int failed = 0;
  failed += test_codegen_main_return();
  failed += test_codegen_struct_access();
  failed += test_codegen_if_and_comparisons();
  failed += test_codegen_not();
  failed += test_codegen_long_branch();
  failed += test_codegen_operators();
  failed += test_codegen_unsigned_comparisons();
  failed += test_codegen_isr();
  failed += test_codegen_globals();
  failed += test_codegen_calls();
  failed += test_codegen_casts();
  failed += test_codegen_uint8_exprs();
  failed += test_codegen_void_ptr_param();
  failed += test_codegen_large_offsets();
  failed += test_codegen_arrays_and_ptr_arith();
  failed += test_codegen_block_scoping();
  failed += test_codegen_unsigned_rshift();
  failed += test_codegen_lvalue_validation();
  failed += test_codegen_call_and_addr_types();
  failed += test_codegen_size_limits();
  failed += test_codegen_struct_errors_and_isr_saves();
  failed += test_codegen_multiline_asm();
  return failed > 0 ? 1 : 0;
}
