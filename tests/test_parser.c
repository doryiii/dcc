#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "codegen.h"
#include "error.h"
#include "parser.h"

static const char* test_src;
static int test_getchar() {
  return *test_src ? (unsigned char)*test_src++ : EOF;
}

static FILE* out_file;
static void file_emit_cb(const char* line) {
  if (out_file) fprintf(out_file, "%s", line);
}

int test_parser_led_blink() {
  const char* source =
      "struct PORT_struct {\n"
      "  uint8_t DIR;\n"
      "  uint8_t DIRSET;\n"
      "};\n"
      "int main(void) {\n"
      "  (*(struct PORT_struct*)0x0440).DIRSET = 1 << 2;\n"
      "  while (1) {\n"
      "    for (uint16_t i=0; i<10000; i++);\n"
      "  }\n"
      "  return 1;\n"
      "}\n";

  test_src = source;
  ASTNode* ast = parse_program(test_getchar);
  if (!ast) {
    fprintf(stderr, "FAIL: parse_program returned NULL\n");
    return 1;
  }

  // Basic structure validation
  if (ast->type != AST_PROGRAM) {
    fprintf(stderr, "FAIL: Expected AST_PROGRAM root\n");
    return 1;
  }

  ASTNode* struct_decl = ast->first_child;
  if (!struct_decl || !struct_decl->next_sibling) {
    fprintf(
        stderr,
        "FAIL: Expected at least 2 top-level declarations (struct and main)\n"
    );
    return 1;
  }

  // Validate Struct
  if (struct_decl->type != AST_STRUCT_DECL ||
      strcmp(struct_decl->as.decl.name, "PORT_struct") != 0) {
    fprintf(stderr, "FAIL: Expected struct PORT_struct declaration\n");
    return 1;
  }

  // Validate main
  ASTNode* main_decl = struct_decl->next_sibling;
  if (main_decl->type != AST_FUNC_DECL ||
      strcmp(main_decl->as.decl.name, "main") != 0) {
    fprintf(stderr, "FAIL: Expected main function declaration\n");
    return 1;
  }

  // Added codegen call per Phase 3 requirements
  out_file = NULL;  // Do not emit to stdout during test
  codegen_set_emit_cb(file_emit_cb);
  codegen(ast);

  ast_free_node(ast);
  codegen_cleanup();
  parser_cleanup();
  ast_free_string_pool();
  printf("PASS: test_parser_led_blink\n");
  return 0;
}

int test_parser_error_recovery() {
  const char* bad_source =
      "int main(void) {\n"
      "  int x = 1 + ;\n"
      "  return x;\n"
      "}\n";
  test_src = bad_source;

  jmp_buf err_buf;
  compiler_set_error_buf(&err_buf);
  int caught = 0;
  if (setjmp(err_buf) != 0) {
    caught = 1;
    parser_cleanup();
    codegen_cleanup();
    ast_free_all();
    ast_free_string_pool();
  } else {
    ASTNode* ast = parse_program(test_getchar);
    ast_free_node(ast);
  }
  compiler_set_error_buf(NULL);

  if (!caught) {
    fprintf(stderr, "FAIL: expected syntax error to trigger longjmp\n");
    return 1;
  }

  // Verify subsequent valid compile succeeds cleanly after recovery
  const char* good_source = "int main(void) { return 7; }";
  test_src = good_source;
  ASTNode* ast = parse_program(test_getchar);
  if (!ast || !ast->first_child) {
    fprintf(stderr, "FAIL: compile after error recovery failed\n");
    return 1;
  }
  ast_free_node(ast);
  parser_cleanup();
  ast_free_string_pool();
  printf("PASS: test_parser_error_recovery\n");
  return 0;
}

int test_parser_precedence_and_associativity() {
  const char* source =
      "int main(void) {\n"
      "  int a = 0;\n"
      "  int b = 0;\n"
      "  a = b = 10 - 3 - 2 + 4 * 5;\n"
      "  int c = 1 || 2 && 3 | 4 ^ 5 & 6 == 7 < 8 << 9 + 10 * 11;\n"
      "  return a + c;\n"
      "}\n";
  test_src = source;
  ASTNode* ast = parse_program(test_getchar);
  if (!ast || !ast->first_child) {
    fprintf(stderr, "FAIL: parse_program failed in precedence test\n");
    return 1;
  }

  // Verify `a = b = ((((10 - 3) - 2) + (4 * 5)))` AST structure
  ASTNode* fn = ast->first_child;
  ASTNode* stmt =
      fn->as.decl.body->first_child->next_sibling->next_sibling;  // a = b = ...
  ASTNode* outer_assign = stmt->as.single_expr.expr;
  if (outer_assign->type != AST_ASSIGN ||
      outer_assign->as.binary.right->type != AST_ASSIGN) {
    fprintf(stderr, "FAIL: expected right-associative AST_ASSIGN\n");
    ast_free_node(ast);
    return 1;
  }
  ASTNode* sum = outer_assign->as.binary.right->as.binary.right;  // (...) + (4*5)
  if (sum->type != AST_BINARY_OP || sum->as.binary.op != TOK_PLUS ||
      sum->as.binary.right->as.binary.op != TOK_STAR ||
      sum->as.binary.left->as.binary.op != TOK_MINUS ||
      sum->as.binary.left->as.binary.left->as.binary.op != TOK_MINUS) {
    fprintf(stderr, "FAIL: unexpected precedence/associativity AST shape\n");
    ast_free_node(ast);
    return 1;
  }

  // Verify second expression folds top-level at TOK_LOG_OR (`1 || (...)`)
  ASTNode* c_decl = stmt->next_sibling;
  ASTNode* c_rhs = c_decl->first_child->as.binary.right;
  if (c_rhs->type != AST_BINARY_OP || c_rhs->as.binary.op != TOK_LOG_OR) {
    fprintf(stderr, "FAIL: expected TOK_LOG_OR at root of precedence chain\n");
    ast_free_node(ast);
    return 1;
  }

  ast_free_node(ast);
  parser_cleanup();
  ast_free_string_pool();
  printf("PASS: test_parser_precedence_and_associativity\n");
  return 0;
}

int main() {
  int failed = 0;
  failed += test_parser_led_blink();
  failed += test_parser_error_recovery();
  failed += test_parser_precedence_and_associativity();

  if (failed == 0) {
    printf("All tests passed!\n");
    return 0;
  } else {
    printf("%d tests failed.\n", failed);
    return 1;
  }
}
