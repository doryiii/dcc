#include "parser.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "error.h"

static Token current_token;

static void advance_token() { current_token = lexer_next_token(); }

static void match(TokenType type) {
  if (current_token.type == type) {
    advance_token();
  } else {
    compiler_error(
        "Error at line %d: Expected %s, got %s\n", current_token.line,
        lexer_token_type_name(type), lexer_token_type_name(current_token.type)
    );
  }
}

static bool check(TokenType type) { return current_token.type == type; }

static ASTNode* parse_expr();
static ASTNode* parse_statement();
static ASTNode* parse_declaration();
static TypeInfo* parse_type();

static TypeInfo* parse_type() {
  bool had_volatile = false;
  while (check(TOK_VOLATILE)) {
    had_volatile = true;
    advance_token();
  }

  TypeInfo* t = NULL;
  if (check(TOK_INT)) {
    t = ast_create_type(TYPE_INT);
    advance_token();
  } else if (check(TOK_VOID)) {
    t = ast_create_type(TYPE_VOID);
    advance_token();
  } else if (check(TOK_UINT8_T)) {
    t = ast_create_type(TYPE_UINT8);
    advance_token();
  } else if (check(TOK_UINT16_T)) {
    t = ast_create_type(TYPE_UINT16);
    advance_token();
  } else if (check(TOK_STRUCT)) {
    advance_token();
    t = ast_create_type(TYPE_STRUCT);
    if (check(TOK_IDENTIFIER)) {
      t->struct_name = intern_string(current_token.text);
      advance_token();
    } else {
      compiler_error(
          "Error at line %d: Expected struct name\n", current_token.line
      );
    }
  } else {
    if (had_volatile) {
      compiler_error(
          "Error at line %d: Expected type after 'volatile'\n",
          current_token.line
      );
    }
    return NULL;
  }

  while (check(TOK_VOLATILE)) advance_token();

  // Parse pointer stars
  while (check(TOK_STAR)) {
    advance_token();
    while (check(TOK_VOLATILE)) advance_token();
    TypeInfo* ptr = ast_create_type(TYPE_POINTER);
    ptr->ptr_to = t;
    t = ptr;
  }
  return t;
}

static ASTNode* parse_primary() {
  ASTNode* node = NULL;
  if (check(TOK_NUMBER)) {
    node = ast_create_node(AST_NUMBER, current_token.line);
    node->as.number.int_val = current_token.int_val;
    advance_token();
  } else if (check(TOK_IDENTIFIER)) {
    node = ast_create_node(AST_VAR_ACCESS, current_token.line);
    node->as.var.name = intern_string(current_token.text);
    advance_token();
  } else if (check(TOK_LPAREN)) {
    advance_token();
    node = parse_expr();
    match(TOK_RPAREN);
  } else {
    compiler_error(
        "Error at line %d: Expected primary expression\n", current_token.line
    );
  }
  return node;
}

static ASTNode* parse_postfix_tail(ASTNode* node) {
  while (true) {
    if (check(TOK_DOT)) {
      advance_token();
      ASTNode* access = ast_create_node(AST_MEMBER_ACCESS, current_token.line);
      access->as.member.expr = node;
      if (check(TOK_IDENTIFIER)) {
        access->as.member.member_name = intern_string(current_token.text);
        advance_token();
      } else {
        compiler_error(
            "Error at line %d: Expected field name after '.'\n",
            current_token.line
        );
      }
      node = access;
    } else if (check(TOK_LBRACKET)) {
      int line = current_token.line;
      advance_token();
      ASTNode* idx = parse_expr();
      match(TOK_RBRACKET);
      ASTNode* add = ast_create_node(AST_BINARY_OP, line);
      add->as.binary.op = TOK_PLUS;
      add->as.binary.left = node;
      add->as.binary.right = idx;
      ASTNode* deref = ast_create_node(AST_UNARY_OP, line);
      deref->as.single_expr.op = TOK_STAR;
      deref->as.single_expr.expr = add;
      node = deref;
    } else if (check(TOK_INC) || check(TOK_DEC)) {
      ASTNode* post = ast_create_node(AST_UNARY_OP, current_token.line);
      post->as.single_expr.op = current_token.type;
      post->as.single_expr.expr = node;
      advance_token();
      node = post;
    } else if (check(TOK_LPAREN)) {
      if (node->type != AST_VAR_ACCESS) {
        compiler_error(
            "Error at line %d: Indirect function calls not supported\n",
            current_token.line
        );
      }
      ASTNode* call_node = ast_create_node(AST_FUNC_CALL, current_token.line);
      call_node->as.call.name = node->as.var.name;
      ast_free_node(node);
      advance_token();
      if (!check(TOK_RPAREN)) {
        while (true) {
          ASTNode* arg = parse_expr();
          ast_add_child(call_node, arg);
          if (check(TOK_COMMA)) {
            advance_token();
          } else {
            break;
          }
        }
      }
      match(TOK_RPAREN);
      node = call_node;
    } else {
      break;
    }
  }
  return node;
}

static ASTNode* parse_postfix() {
  return parse_postfix_tail(parse_primary());
}

static ASTNode* parse_unary() {
  compiler_check_stack();
  if (check(TOK_LPAREN)) {
    int line = current_token.line;
    advance_token();
    TypeInfo* cast_type = parse_type();
    if (cast_type) {
      match(TOK_RPAREN);
      ASTNode* node = ast_create_node(AST_CAST, line);
      node->as.single_expr.var_type = cast_type;
      node->as.single_expr.expr = parse_unary();
      return node;
    }
    ASTNode* node = parse_expr();
    match(TOK_RPAREN);
    return parse_postfix_tail(node);
  }
  if (check(TOK_STAR) || check(TOK_AMP) || check(TOK_INC) || check(TOK_DEC) ||
      check(TOK_MINUS) || check(TOK_NOT)) {
    ASTNode* node = ast_create_node(AST_UNARY_OP, current_token.line);
    node->as.single_expr.op = current_token.type;
    advance_token();
    node->as.single_expr.expr = parse_unary();
    return node;
  }
  return parse_postfix();
}

static int binary_op_prec(TokenType type) {
  switch (type) {
    case TOK_LOG_OR:
      return 1;
    case TOK_LOG_AND:
      return 2;
    case TOK_BIT_OR:
      return 3;
    case TOK_BIT_XOR:
      return 4;
    case TOK_AMP:
      return 5;
    case TOK_EQ:
    case TOK_NEQ:
      return 6;
    case TOK_LT:
    case TOK_GT:
    case TOK_LE:
    case TOK_GE:
      return 7;
    case TOK_LSHIFT:
    case TOK_RSHIFT:
      return 8;
    case TOK_PLUS:
    case TOK_MINUS:
      return 9;
    case TOK_STAR:
    case TOK_SLASH:
      return 10;
    default:
      return 0;
  }
}

static ASTNode* parse_binary(int min_prec) {
  compiler_check_stack();
  ASTNode* left = parse_unary();
  while (true) {
    int prec = binary_op_prec(current_token.type);
    if (prec < min_prec) break;
    TokenType op = current_token.type;
    int line = current_token.line;
    advance_token();
    ASTNode* right = parse_binary(prec + 1);
    ASTNode* node = ast_create_node(AST_BINARY_OP, line);
    node->as.binary.op = op;
    node->as.binary.left = left;
    node->as.binary.right = right;
    left = node;
  }
  return left;
}

static ASTNode* parse_assignment() {
  ASTNode* left = parse_binary(1);
  if (check(TOK_ASSIGN)) {
    ASTNode* node = ast_create_node(AST_ASSIGN, current_token.line);
    node->as.binary.left = left;
    advance_token();
    node->as.binary.right = parse_assignment();  // right-associative
    return node;
  }
  return left;
}

static ASTNode* parse_expr() {
  compiler_check_stack();
  return parse_assignment();
}

static TypeInfo* parse_optional_array_suffix(TypeInfo* elem_type) {
  if (!check(TOK_LBRACKET)) return elem_type;
  int line = current_token.line;
  advance_token();
  if (elem_type->base == TYPE_VOID) {
    compiler_error(
        "Error at line %d: array element cannot have type void\n", line
    );
  }
  if (!check(TOK_NUMBER) || current_token.int_val <= 0 ||
      current_token.int_val > 16384) {
    compiler_error(
        "Error at line %d: array size must be 1..16384\n", line
    );
  }
  int len = (int)current_token.int_val;
  advance_token();
  match(TOK_RBRACKET);
  TypeInfo* arr = ast_create_type(TYPE_ARRAY);
  arr->ptr_to = elem_type;
  arr->array_len = len;
  return arr;
}

static ASTNode* parse_local_var_decl(TypeInfo* t) {
  ASTNode* decl = ast_create_node(AST_VAR_DECL, current_token.line);
  if (check(TOK_IDENTIFIER)) {
    decl->as.decl.name = intern_string(current_token.text);
    advance_token();
  } else {
    compiler_error(
        "Error at line %d: Expected identifier in var decl\n",
        current_token.line
    );
  }
  t = parse_optional_array_suffix(t);
  decl->as.decl.var_type = t;
  if (check(TOK_ASSIGN)) {
    if (t->base == TYPE_ARRAY) {
      compiler_error(
          "Error at line %d: local array initializers not supported\n",
          current_token.line
      );
    }
    advance_token();
    ASTNode* assign = ast_create_node(AST_ASSIGN, current_token.line);
    ASTNode* var_access = ast_create_node(AST_VAR_ACCESS, current_token.line);
    var_access->as.var.name = decl->as.decl.name;
    assign->as.binary.left = var_access;
    assign->as.binary.right = parse_expr();
    ast_add_child(decl, assign);
  }
  match(TOK_SEMICOLON);
  return decl;
}

static ASTNode* parse_block() {
  ASTNode* node = ast_create_node(AST_BLOCK, current_token.line);
  match(TOK_LBRACE);
  while (!check(TOK_RBRACE) && !check(TOK_EOF)) {
    TypeInfo* t = parse_type();
    if (t) {
      ast_add_child(node, parse_local_var_decl(t));
    } else {
      ast_add_child(node, parse_statement());
    }
  }
  match(TOK_RBRACE);
  return node;
}

static ASTNode* parse_statement() {
  compiler_check_stack();
  if (check(TOK_IF)) {
    ASTNode* node = ast_create_node(AST_IF, current_token.line);
    advance_token();
    match(TOK_LPAREN);
    node->as.if_stmt.cond = parse_expr();
    match(TOK_RPAREN);
    node->as.if_stmt.then_branch = parse_statement();
    if (check(TOK_ELSE)) {
      advance_token();
      node->as.if_stmt.else_branch = parse_statement();
    }
    return node;
  } else if (check(TOK_WHILE)) {
    ASTNode* node = ast_create_node(AST_WHILE, current_token.line);
    advance_token();
    match(TOK_LPAREN);
    node->as.loop.cond = parse_expr();
    match(TOK_RPAREN);
    node->as.loop.body = parse_statement();
    return node;
  } else if (check(TOK_FOR)) {
    ASTNode* node = ast_create_node(AST_FOR, current_token.line);
    advance_token();
    match(TOK_LPAREN);

    TypeInfo* init_type = parse_type();
    if (init_type) {
      node->as.loop.init = parse_local_var_decl(init_type);
    } else if (!check(TOK_SEMICOLON)) {
      node->as.loop.init = parse_expr();
      match(TOK_SEMICOLON);
    } else {
      match(TOK_SEMICOLON);
    }

    if (!check(TOK_SEMICOLON)) node->as.loop.cond = parse_expr();
    match(TOK_SEMICOLON);

    if (!check(TOK_RPAREN)) node->as.loop.inc = parse_expr();
    match(TOK_RPAREN);

    node->as.loop.body = parse_statement();
    return node;
  } else if (check(TOK_ASM)) {
    ASTNode* node = ast_create_node(AST_ASM, current_token.line);
    advance_token();  // __asm__
    match(TOK_LPAREN);
    if (check(TOK_STRING)) {
      node->as.inline_asm.asm_text = intern_string(current_token.text);
      advance_token();
    } else {
      compiler_error(
          "Error at line %d: expected string literal in __asm__\n",
          current_token.line
      );
    }

    // Optional colons for inputs/outputs/clobbers (ignoring them for now)
    while (!check(TOK_SEMICOLON) && !check(TOK_RPAREN) && !check(TOK_EOF)) {
      if (check(TOK_COLON)) {
        advance_token();
        // Skip until next colon or RPAREN
        while (!check(TOK_COLON) && !check(TOK_RPAREN) && !check(TOK_EOF)) {
          advance_token();
        }
      } else {
        break;
      }
    }

    match(TOK_RPAREN);
    match(TOK_SEMICOLON);
    return node;
  } else if (check(TOK_RETURN)) {
    ASTNode* node = ast_create_node(AST_RETURN, current_token.line);
    advance_token();
    if (!check(TOK_SEMICOLON)) {
      node->as.single_expr.expr = parse_expr();
    }
    match(TOK_SEMICOLON);
    return node;
  } else if (check(TOK_LBRACE)) {
    return parse_block();
  } else if (check(TOK_SEMICOLON)) {
    advance_token();
    return ast_create_node(AST_BLOCK, current_token.line);  // Empty statement
  } else {
    ASTNode* node = ast_create_node(AST_EXPR_STMT, current_token.line);
    node->as.single_expr.expr = parse_expr();
    match(TOK_SEMICOLON);
    return node;
  }
}

static ASTNode* parse_declaration() {
  TypeInfo* type = parse_type();
  if (!type) {
    compiler_error(
        "Error at line %d: Expected declaration\n", current_token.line
    );
  }

  if (type->base == TYPE_STRUCT && check(TOK_LBRACE)) {
    // Struct definition
    ASTNode* node = ast_create_node(AST_STRUCT_DECL, current_token.line);
    node->as.decl.name = intern_string(type->struct_name);
    ast_free_type(type);
    match(TOK_LBRACE);
    while (!check(TOK_RBRACE) && !check(TOK_EOF)) {
      TypeInfo* mem_type = parse_type();
      if (!mem_type) {
        compiler_error(
            "Error at line %d: expected type in struct\n", current_token.line
        );
      }
      ASTNode* mem = ast_create_node(AST_VAR_DECL, current_token.line);
      if (check(TOK_IDENTIFIER)) {
        mem->as.decl.name = intern_string(current_token.text);
        advance_token();
      } else {
        compiler_error(
            "Error at line %d: expected identifier in struct member\n",
            current_token.line
        );
      }
      mem->as.decl.var_type = parse_optional_array_suffix(mem_type);
      mem->as.decl.array_size = 1;

      match(TOK_SEMICOLON);
      ast_add_child(node, mem);
    }
    match(TOK_RBRACE);
    match(TOK_SEMICOLON);
    return node;
  }

  if (check(TOK_IDENTIFIER)) {
    char* name = intern_string(current_token.text);
    advance_token();

    if (check(TOK_LPAREN)) {
      // Function declaration
      ASTNode* node = ast_create_node(AST_FUNC_DECL, current_token.line);
      node->as.decl.var_type = type;
      node->as.decl.name = name;
      match(TOK_LPAREN);

      // params
      while (!check(TOK_RPAREN) && !check(TOK_EOF)) {
        TypeInfo* ptype = parse_type();
        if (!ptype) {
          compiler_error(
              "Error at line %d: expected parameter type\n", current_token.line
          );
        }
        if (ptype->base == TYPE_VOID) {
          ast_free_type(ptype);
          if (!node->first_child && check(TOK_RPAREN)) {
            break;
          }
          compiler_error(
              "Error at line %d: parameter cannot have type void\n",
              current_token.line
          );
        }
        ASTNode* pdecl = ast_create_node(AST_VAR_DECL, current_token.line);
        pdecl->as.decl.var_type = ptype;
        if (check(TOK_IDENTIFIER)) {
          pdecl->as.decl.name = intern_string(current_token.text);
          advance_token();
        } else if (!check(TOK_COMMA) && !check(TOK_RPAREN) &&
                   !check(TOK_LBRACKET)) {
          compiler_error(
              "Error at line %d: expected parameter name\n", current_token.line
          );
        }
        // In C, array parameters `T a[]` / `T a[N]` decay to `T* a`.
        if (check(TOK_LBRACKET)) {
          advance_token();
          if (check(TOK_NUMBER)) advance_token();
          match(TOK_RBRACKET);
          TypeInfo* ptr = ast_create_type(TYPE_POINTER);
          ptr->ptr_to = ptype;
          pdecl->as.decl.var_type = ptr;
        }
        ast_add_child(node, pdecl);
        if (check(TOK_COMMA)) {
          advance_token();
        } else {
          break;
        }
      }
      match(TOK_RPAREN);
      if (check(TOK_SEMICOLON)) {  // Prototype: body stays NULL
        advance_token();
        return node;
      }
      node->as.decl.body = parse_block();
      return node;
    } else {
      // Global Var
      ASTNode* node = ast_create_node(AST_VAR_DECL, current_token.line);
      type = parse_optional_array_suffix(type);
      node->as.decl.var_type = type;
      node->as.decl.name = name;
      if (check(TOK_ASSIGN)) {
        advance_token();
        if (check(TOK_LBRACE)) {
          if (type->base != TYPE_ARRAY) {
            compiler_error(
                "Error at line %d: braced initializer requires array type\n",
                current_token.line
            );
          }
          advance_token();
          while (!check(TOK_RBRACE) && !check(TOK_EOF)) {
            ast_add_child(node, parse_expr());
            if (check(TOK_COMMA)) {
              advance_token();
            } else {
              break;
            }
          }
          match(TOK_RBRACE);
        } else {
          if (type->base == TYPE_ARRAY) {
            compiler_error(
                "Error at line %d: array initializer must use '{...}'\n",
                current_token.line
            );
          }
          ast_add_child(node, parse_expr());
        }
      }
      match(TOK_SEMICOLON);
      return node;
    }
  }
  compiler_error("Error at line %d: expected identifier\n", current_token.line);
}

void parser_cleanup(void) {
  current_token.text = NULL;
  lexer_cleanup();
}

void parser_init(int (*getchar_cb)(void)) {
  lexer_init(getchar_cb);
  current_token = lexer_next_token();
}

ASTNode* parse_top_level_declaration(void) {
  if (current_token.type == TOK_EOF) return NULL;
  return parse_declaration();
}

ASTNode* parse_program(int (*getchar_cb)(void)) {
  parser_init(getchar_cb);

  ASTNode* prog = ast_create_node(AST_PROGRAM, 0);
  while (current_token.type != TOK_EOF) {
    ast_add_child(prog, parse_declaration());
  }
  return prog;
}
