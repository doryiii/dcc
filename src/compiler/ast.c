#include "ast.h"

#include <stdlib.h>
#include <string.h>

#include "error.h"

typedef struct AllocHeader {
  struct AllocHeader* next;
} AllocHeader;

static AllocHeader* live_allocs = NULL;

static void* ast_alloc(size_t size) {
  AllocHeader* hdr = (AllocHeader*)calloc(1, sizeof(AllocHeader) + size);
  if (!hdr) compiler_error("Error: Out of memory\n");
  hdr->next = live_allocs;
  live_allocs = hdr;
  return (void*)(hdr + 1);
}

static void ast_dealloc(void* ptr) {
  if (!ptr) return;
  AllocHeader* target = ((AllocHeader*)ptr) - 1;
  AllocHeader** curr = &live_allocs;
  while (*curr) {
    if (*curr == target) {
      *curr = target->next;
      free(target);
      return;
    }
    curr = &(*curr)->next;
  }
}

void ast_free_all(void) {
  while (live_allocs) {
    AllocHeader* next = live_allocs->next;
    free(live_allocs);
    live_allocs = next;
  }
}

typedef struct StringPoolNode {
  struct StringPoolNode* next;
  char str[];
} StringPoolNode;

static StringPoolNode* string_pool = NULL;

char* intern_string(const char* str) {
  if (!str) return NULL;
  for (StringPoolNode* node = string_pool; node != NULL; node = node->next) {
    if (strcmp(node->str, str) == 0) return node->str;
  }
  StringPoolNode* new_node =
      (StringPoolNode*)malloc(sizeof(StringPoolNode) + strlen(str) + 1);
  if (!new_node) compiler_error("Error: Out of memory\n");
  strcpy(new_node->str, str);
  new_node->next = string_pool;
  string_pool = new_node;
  return new_node->str;
}

void ast_free_string_pool(void) {
  StringPoolNode* current = string_pool;
  while (current != NULL) {
    StringPoolNode* next = current->next;
    free(current);
    current = next;
  }
  string_pool = NULL;
}

ASTNode* ast_create_node(ASTNodeType type, int line) {
  ASTNode* node = (ASTNode*)ast_alloc(sizeof(ASTNode));
  node->type = type;
  node->line = line;
  return node;
}

void ast_add_child(ASTNode* parent, ASTNode* child) {
  if (!parent->first_child) {
    parent->first_child = child;
  } else {
    ASTNode* current = parent->first_child;
    while (current->next_sibling) {
      current = current->next_sibling;
    }
    current->next_sibling = child;
  }
}

TypeInfo* ast_create_type(BaseType base) {
  TypeInfo* t = (TypeInfo*)ast_alloc(sizeof(TypeInfo));
  t->base = base;
  return t;
}

TypeInfo* ast_clone_type(TypeInfo* type) {
  if (!type) return NULL;
  TypeInfo* clone = ast_create_type(type->base);
  clone->struct_name = type->struct_name;
  clone->array_len = type->array_len;
  clone->ptr_to = ast_clone_type(type->ptr_to);
  return clone;
}

void ast_free_type(TypeInfo* type) {
  if (!type) return;
  if (type->ptr_to) ast_free_type(type->ptr_to);
  ast_dealloc(type);
}

void ast_free_node(ASTNode* node) {
  if (!node) return;

  // Free children (intrusive linked list)
  ASTNode* child = node->first_child;
  while (child) {
    ASTNode* next = child->next_sibling;
    ast_free_node(child);
    child = next;
  }

  // Free node specific data
  switch (node->type) {
    case AST_VAR_DECL:
    case AST_FUNC_DECL:
    case AST_STRUCT_DECL:
      if (node->as.decl.var_type) ast_free_type(node->as.decl.var_type);
      if (node->as.decl.body) ast_free_node(node->as.decl.body);
      break;

    case AST_IF:
      if (node->as.if_stmt.cond) ast_free_node(node->as.if_stmt.cond);
      if (node->as.if_stmt.then_branch)
        ast_free_node(node->as.if_stmt.then_branch);
      if (node->as.if_stmt.else_branch)
        ast_free_node(node->as.if_stmt.else_branch);
      break;

    case AST_WHILE:
    case AST_FOR:
      if (node->as.loop.init) ast_free_node(node->as.loop.init);
      if (node->as.loop.cond) ast_free_node(node->as.loop.cond);
      if (node->as.loop.inc) ast_free_node(node->as.loop.inc);
      if (node->as.loop.body) ast_free_node(node->as.loop.body);
      break;

    case AST_RETURN:
    case AST_EXPR_STMT:
    case AST_UNARY_OP:
    case AST_CAST:
      if (node->as.single_expr.expr) ast_free_node(node->as.single_expr.expr);
      if (node->as.single_expr.var_type)
        ast_free_type(node->as.single_expr.var_type);
      break;

    case AST_ASSIGN:
    case AST_BINARY_OP:
      if (node->as.binary.left) ast_free_node(node->as.binary.left);
      if (node->as.binary.right) ast_free_node(node->as.binary.right);
      break;

    case AST_MEMBER_ACCESS:
      if (node->as.member.expr) ast_free_node(node->as.member.expr);
      break;

    case AST_ASM:
    case AST_VAR_ACCESS:
      break;

    case AST_PROGRAM:
    case AST_BLOCK:
    case AST_NUMBER:
    case AST_FUNC_CALL:
      // Handled by generic children or no dynamic memory
      break;
  }

  ast_dealloc(node);
}
