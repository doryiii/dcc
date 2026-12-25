#include "codegen.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "error.h"
#include "lexer.h"

typedef struct Symbol {
  char* name;
  int offset;
  int scope_depth;
  TypeInfo* type;
  struct Symbol* next;
} Symbol;

typedef struct Member {
  char* name;
  int offset;
  TypeInfo* type;
  struct Member* next;
} Member;

typedef struct StructDef {
  char* name;
  Member* members;
  int size;
  struct StructDef* next;
} StructDef;

#define AVR128DB28_SRAM_START 0x4000
#define AVR128DB28_SRAM_END 0x7FFF

typedef struct GlobalInit {
  uint16_t addr;
  uint16_t value;
  uint8_t size;
  struct GlobalInit* next;
} GlobalInit;

// Function signature seen via a prototype or definition, so calls know the
// return type (pointer scaling, load width, signedness) and argument count.
typedef struct FuncSig {
  char* name;
  TypeInfo* ret_type;
  int num_params;
  bool defined;
  struct FuncSig* next;
} FuncSig;

typedef struct {
  Symbol* symbols;
  Symbol* globals;
  GlobalInit* global_inits;
  StructDef* structs;
  FuncSig* funcs;
  int stack_offset;
  int scope_depth;
  uint16_t next_global_addr;
  int label_count;
  char* current_func_end_label;
  TypeInfo* current_func_return_type;
  uint64_t defined_vectors;
} CodegenState;

static CodegenState state;

static void (*emit_cb)(const char*) = NULL;

void codegen_set_emit_cb(void (*cb)(const char*)) { emit_cb = cb; }

// One shared line buffer instead of a 128-byte buffer in every caller's stack
// frame: codegen recursion is deep, and on the AVR the per-frame buffers
// were the bulk of its stack usage. emit_cb must not re-enter EMIT.
static char emit_buf[128];

__attribute__((format(printf, 1, 2))) static void emit_fmt(
    const char* fmt, ...
) {
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(emit_buf, sizeof(emit_buf), fmt, ap);
  va_end(ap);
  if (emit_cb) emit_cb(emit_buf);
}

#define EMIT(...) emit_fmt(__VA_ARGS__)

static int get_type_size(TypeInfo* t, uint16_t line);

static StructDef* find_struct(char* name);
static Member* find_member(StructDef* sd, char* name);

static void visit_struct_decl(ASTNode* node) {
  if (find_struct(node->as.decl.name)) {
    compiler_error(
        "Codegen error at line %d: redefinition of struct '%s'\n", node->line,
        node->as.decl.name
    );
  }
  if (!node->first_child) {
    compiler_error(
        "Codegen error at line %d: struct '%s' has no members\n", node->line,
        node->as.decl.name
    );
  }
  StructDef* sd = (StructDef*)calloc(1, sizeof(StructDef));
  if (!sd) compiler_error("Error: Out of memory\n");
  sd->name = intern_string(node->as.decl.name);
  sd->size = -1;  // Incomplete until laid out (catches self-containment)
  // Link immediately so codegen_cleanup() frees it if a later error longjmps.
  sd->next = state.structs;
  state.structs = sd;
  int offset = 0;

  ASTNode* mem_node = node->first_child;
  while (mem_node) {
    if (find_member(sd, mem_node->as.decl.name)) {
      compiler_error(
          "Codegen error at line %d: duplicate member '%s' in struct '%s'\n",
          mem_node->line, mem_node->as.decl.name, sd->name
      );
    }
    Member* m = (Member*)calloc(1, sizeof(Member));
    if (!m) compiler_error("Error: Out of memory\n");
    m->next = sd->members;
    sd->members = m;
    m->name = intern_string(mem_node->as.decl.name);
    m->offset = offset;
    m->type = ast_clone_type(mem_node->as.decl.var_type);

    int member_size = get_type_size(m->type, mem_node->line);
    // Compare before adding: 16384 + 16384 overflows a 16-bit AVR int.
    if (member_size > 16384 - offset) {
      compiler_error(
          "Codegen error at line %d: struct '%s' too large\n", node->line,
          sd->name
      );
    }
    offset += member_size;

    mem_node = mem_node->next_sibling;
  }
  sd->size = offset;
}

static StructDef* find_struct(char* name) {
  StructDef* s = state.structs;
  while (s) {
    if (strcmp(s->name, name) == 0) return s;
    s = s->next;
  }
  return NULL;
}

static Member* find_member(StructDef* sd, char* name) {
  Member* m = sd->members;
  while (m) {
    if (strcmp(m->name, name) == 0) return m;
    m = m->next;
  }
  return NULL;
}

static void push_symbol(char* name, int offset, TypeInfo* type, uint16_t line) {
  for (Symbol* cur = state.symbols;
       cur != NULL && cur->scope_depth == state.scope_depth; cur = cur->next) {
    if (strcmp(cur->name, name) == 0) {
      compiler_error(
          "Codegen error at line %d: duplicate local variable '%s'\n", line,
          name
      );
    }
  }
  Symbol* s = (Symbol*)malloc(sizeof(Symbol));
  if (!s) compiler_error("Error: Out of memory\n");
  s->name = intern_string(name);
  s->offset = offset;
  s->scope_depth = state.scope_depth;
  s->type = type;
  s->next = state.symbols;
  state.symbols = s;
}

static void pop_symbols_until(Symbol* mark) {
  while (state.symbols != mark && state.symbols != NULL) {
    Symbol* next = state.symbols->next;
    free(state.symbols);
    state.symbols = next;
  }
}

static Symbol* find_symbol(char* name) {
  Symbol* s = state.symbols;
  while (s) {
    if (strcmp(s->name, name) == 0) return s;
    s = s->next;
  }
  return NULL;
}

static void clear_symbols() {
  pop_symbols_until(NULL);
  state.scope_depth = 0;
}

static Symbol* find_global(char* name) {
  Symbol* s = state.globals;
  while (s) {
    if (strcmp(s->name, name) == 0) return s;
    s = s->next;
  }
  return NULL;
}

static void clear_globals() {
  FuncSig* f = state.funcs;
  while (f) {
    FuncSig* next = f->next;
    ast_free_type(f->ret_type);
    free(f);
    f = next;
  }
  state.funcs = NULL;

  Symbol* g = state.globals;
  while (g) {
    Symbol* next = g->next;
    ast_free_type(g->type);
    free(g);
    g = next;
  }
  state.globals = NULL;

  GlobalInit* gi = state.global_inits;
  while (gi) {
    GlobalInit* next = gi->next;
    free(gi);
    gi = next;
  }
  state.global_inits = NULL;
}

static int get_type_size(TypeInfo* t, uint16_t line) {
  if (!t) return 1;
  switch (t->base) {
    case TYPE_UINT8:
      return 1;
    case TYPE_INT:
    case TYPE_UINT16:
    case TYPE_POINTER:
      return 2;
    case TYPE_ARRAY: {
      // 32-bit product: elem_size * array_len can overflow a 16-bit AVR int.
      int32_t size = (int32_t)get_type_size(t->ptr_to, line) * t->array_len;
      if (size > 16384) {
        compiler_error("Codegen error at line %d: array too large\n", line);
      }
      return (int)size;
    }
    case TYPE_STRUCT: {
      StructDef* sd = find_struct(t->struct_name);
      if (!sd) {
        compiler_error(
            "Codegen error at line %d: unknown struct '%s'\n", line,
            t->struct_name ? t->struct_name : "<anon>"
        );
      }
      if (sd->size < 0) {
        compiler_error(
            "Codegen error at line %d: struct '%s' contains itself\n", line,
            sd->name
        );
      }
      return sd->size;
    }
    case TYPE_VOID:
      compiler_error(
          "Codegen error at line %d: variable cannot have type void\n", line
      );
  }
  return 1;
}

// Byte width of a value moved through r24:r25. Untyped expressions (e.g.
// `*(x + 1)` on a plain int) default to 1 byte.
static int scalar_size(TypeInfo* t, uint16_t line) {
  if (!t) return 1;
  switch (t->base) {
    case TYPE_INT:
    case TYPE_UINT16:
    case TYPE_POINTER:
      return 2;
    case TYPE_VOID:
      compiler_error(
          "Codegen error at line %d: cannot dereference void*\n", line
      );
    case TYPE_STRUCT:
      compiler_error(
          "Codegen error at line %d: struct values cannot be copied; use "
          "members or pointers\n",
          line
      );
    case TYPE_ARRAY:
      compiler_error(
          "Codegen error at line %d: array type is not assignable\n", line
      );
    default:
      return 1;
  }
}

static int next_label() { return state.label_count++; }

// Adds signed 16-bit delta to register pair r(reg_lo):r(reg_lo+1) (Y=28, Z=30).
// Uses single-word adiw/sbiw when within 6-bit [0..63] range, otherwise 16-bit
// subi/sbci with two's-complement negation.
static void emit_add_word_reg(int reg_lo, int delta) {
  if (delta == 0) return;
  if (delta > 0 && delta <= 63) {
    EMIT("    adiw r%d, %d\n", reg_lo, delta);
  } else if (delta < 0 && delta >= -63) {
    EMIT("    sbiw r%d, %d\n", reg_lo, -delta);
  } else {
    uint16_t sub = (uint16_t)(-(int32_t)delta);
    EMIT("    subi r%d, 0x%02X\n", reg_lo, sub & 0xFF);
    EMIT("    sbci r%d, 0x%02X\n", reg_lo + 1, (sub >> 8) & 0xFF);
  }
}

static void visit(ASTNode* node);

static void visit_program(ASTNode* node) {
  ASTNode* child = node->first_child;
  while (child) {
    visit(child);
    child = child->next_sibling;
  }
}

static void compute_stack_peak(ASTNode* node, int* cur, int* peak) {
  if (!node) return;
  compiler_check_stack();
  switch (node->type) {
    case AST_VAR_DECL: {
      int size = get_type_size(node->as.decl.var_type, node->line);
      if (size > 16384 - *cur) {
        compiler_error(
            "Codegen error at line %d: stack frame exceeds SRAM\n", node->line
        );
      }
      *cur += size;
      if (*cur > *peak) *peak = *cur;
      break;
    }
    case AST_BLOCK: {
      int saved = *cur;
      for (ASTNode* c = node->first_child; c != NULL; c = c->next_sibling) {
        compute_stack_peak(c, cur, peak);
      }
      *cur = saved;
      break;
    }
    case AST_IF: {
      int saved = *cur;
      compute_stack_peak(node->as.if_stmt.then_branch, cur, peak);
      *cur = saved;
      compute_stack_peak(node->as.if_stmt.else_branch, cur, peak);
      *cur = saved;
      break;
    }
    case AST_WHILE: {
      int saved = *cur;
      compute_stack_peak(node->as.loop.body, cur, peak);
      *cur = saved;
      break;
    }
    case AST_FOR: {
      int saved = *cur;
      if (node->as.loop.init && node->as.loop.init->type == AST_VAR_DECL) {
        compute_stack_peak(node->as.loop.init, cur, peak);
      }
      compute_stack_peak(node->as.loop.body, cur, peak);
      *cur = saved;
      break;
    }
    default:
      break;
  }
}

static void visit_block_contents(ASTNode* node);

#define AVR128DB28_NUM_VECTORS 42

static int parse_isr_vector(ASTNode* node) {
  const char* name = node->as.decl.name;
  if (!name || strncmp(name, "__vector_", 9) != 0) return 0;
  char* end = NULL;
  long vec = strtol(name + 9, &end, 10);
  if (end == name + 9 || *end != '\0' || vec < 1 ||
      vec >= AVR128DB28_NUM_VECTORS) {
    compiler_error(
        "Codegen error at line %d: invalid interrupt vector '%s' (expected "
        "__vector_1..__vector_%d)\n",
        node->line, name, AVR128DB28_NUM_VECTORS - 1
    );
  }
  return (int)vec;
}

static FuncSig* find_func(const char* name) {
  for (FuncSig* f = state.funcs; f != NULL; f = f->next) {
    if (strcmp(f->name, name) == 0) return f;
  }
  return NULL;
}

// Records a prototype or definition. Returns false for a bare prototype.
static bool declare_func(ASTNode* node) {
  int num_params = 0;
  for (ASTNode* p = node->first_child; p != NULL; p = p->next_sibling) {
    if (node->as.decl.body && !p->as.decl.name) {
      compiler_error(
          "Codegen error at line %d: parameter name omitted in definition of "
          "%s\n",
          p->line, node->as.decl.name
      );
    }
    num_params++;
  }
  FuncSig* f = find_func(node->as.decl.name);
  if (f) {
    if (f->num_params != num_params) {
      compiler_error(
          "Codegen error at line %d: conflicting parameter count for %s\n",
          node->line, node->as.decl.name
      );
    }
    if (f->defined && node->as.decl.body) {
      compiler_error(
          "Codegen error at line %d: redefinition of function %s\n",
          node->line, node->as.decl.name
      );
    }
  } else {
    f = (FuncSig*)malloc(sizeof(FuncSig));
    if (!f) compiler_error("Error: Out of memory\n");
    f->name = intern_string(node->as.decl.name);
    f->ret_type = NULL;
    f->num_params = num_params;
    f->defined = false;
    f->next = state.funcs;
    state.funcs = f;
    f->ret_type = ast_clone_type(node->as.decl.var_type);
  }
  if (!node->as.decl.body) return false;
  f->defined = true;
  return true;
}

// noinline: keeps end_label[] out of the recursive visit() stack frame.
__attribute__((noinline)) static void visit_func_decl(ASTNode* node) {
  if (node->as.decl.var_type && node->as.decl.var_type->base == TYPE_STRUCT) {
    compiler_error(
        "Codegen error at line %d: functions cannot return a struct by "
        "value\n",
        node->line
    );
  }
  if (!declare_func(node)) return;

  clear_symbols();
  int isr_vec = parse_isr_vector(node);
  bool is_isr = (isr_vec > 0);
  if (is_isr) {
    if (node->first_child) {
      compiler_error(
          "Codegen error at line %d: ISR %s cannot take parameters\n",
          node->line, node->as.decl.name
      );
    }
    state.defined_vectors |= (1ULL << isr_vec);
  }

  int cur_stack = 0;
  int total_stack = 0;
  for (ASTNode* child = node->first_child; child != NULL;
       child = child->next_sibling) {
    if (child->as.decl.var_type &&
        child->as.decl.var_type->base == TYPE_STRUCT) {
      compiler_error(
          "Codegen error at line %d: struct parameters must be passed by "
          "pointer\n",
          child->line
      );
    }
    cur_stack += get_type_size(child->as.decl.var_type, child->line);
  }
  total_stack = cur_stack;
  compute_stack_peak(node->as.decl.body, &cur_stack, &total_stack);

  if (total_stack > 16384) {
    compiler_error(
        "Codegen error at line %d: stack frame size (%d) exceeds SRAM\n",
        node->line, total_stack
    );
  }

  state.stack_offset = 1;
  char end_label[64];
  snprintf(end_label, sizeof(end_label), ".L_end_%s", node->as.decl.name);
  state.current_func_end_label = end_label;
  state.current_func_return_type = node->as.decl.var_type;

  EMIT(".global %s\n", node->as.decl.name);
  EMIT("%s:\n", node->as.decl.name);

  // Function Prologue
  if (is_isr) {
    EMIT("    push r1\n");
    EMIT("    push r0\n");
    EMIT("    in r0, 0x3F ; SREG\n");
    EMIT("    push r0\n");
    EMIT("    clr r1\n");
    // r8..r15 carry arguments 6..9 of an in-flight call in the interrupted
    // code, and any function the ISR calls may load them.
    for (int r = 8; r <= 27; r++) {
      EMIT("    push r%d\n", r);
    }
    EMIT("    push r30\n");
    EMIT("    push r31\n");
  }
  EMIT("    push r28\n");
  EMIT("    push r29\n");

  if (total_stack > 0) {
    EMIT("    in r28, 0x3D ; SPL\n");
    EMIT("    in r29, 0x3E ; SPH\n");
    emit_add_word_reg(28, -total_stack);
    EMIT("    out 0x3D, r28\n");
    EMIT("    out 0x3E, r29\n");
  } else {
    EMIT("    in r28, 0x3D\n");
    EMIT("    in r29, 0x3E\n");
  }

  // Load parameters into stack frame (outer function scope = depth 1)
  state.scope_depth = 1;
  ASTNode* param = node->first_child;
  int arg_idx = 0;
  while (param) {
    int reg = 24 - (arg_idx * 2);
    if (reg < 8) {
      compiler_error(
          "Codegen error at line %d: Too many parameters for %s\n", param->line,
          node->as.decl.name
      );
    }
    int size = get_type_size(param->as.decl.var_type, param->line);
    push_symbol(
        param->as.decl.name, state.stack_offset, param->as.decl.var_type,
        param->line
    );
    if (size == 1) {
      EMIT("    std Y+%d, r%d\n", state.stack_offset, reg);
    } else {
      EMIT("    std Y+%d, r%d\n", state.stack_offset, reg);
      EMIT("    std Y+%d, r%d\n", state.stack_offset + 1, reg + 1);
    }
    state.stack_offset += size;
    arg_idx++;
    param = param->next_sibling;
  }

  // Body shares scope_depth 1 with parameters so redeclaring a parameter name
  // at top level is caught, while inner `{ ... }` blocks enter scope_depth >= 2
  if (node->as.decl.body) {
    visit_block_contents(node->as.decl.body);
  }
  clear_symbols();

  // Epilogue
  EMIT("%s:\n", end_label);
  if (total_stack > 0) {
    emit_add_word_reg(28, total_stack);
    EMIT("    out 0x3D, r28\n");
    EMIT("    out 0x3E, r29\n");
  }

  EMIT("    pop r29\n");
  EMIT("    pop r28\n");
  if (is_isr) {
    EMIT("    pop r31\n");
    EMIT("    pop r30\n");
    for (int r = 27; r >= 8; r--) {
      EMIT("    pop r%d\n", r);
    }
    EMIT("    pop r0\n");
    EMIT("    out 0x3F, r0 ; SREG\n");
    EMIT("    pop r0\n");
    EMIT("    pop r1\n");
    EMIT("    reti\n\n");
  } else {
    EMIT("    ret\n\n");
  }
  state.current_func_end_label = NULL;
  state.current_func_return_type = NULL;
}

static bool is_unsigned_expr(ASTNode* node);
static TypeInfo* get_expr_type(ASTNode* node);

static bool is_ptr_like(TypeInfo* t) {
  return t && (t->base == TYPE_POINTER || t->base == TYPE_ARRAY);
}

static int get_pointee_stride(TypeInfo* t, uint16_t line) {
  if (!t || !t->ptr_to || t->ptr_to->base == TYPE_VOID) {
    compiler_error(
        "Codegen error at line %d: pointer arithmetic on void*\n", line
    );
  }
  return get_type_size(t->ptr_to, line);
}

static int16_t eval_const_expr(ASTNode* expr) {
  if (!expr) return 0;
  compiler_check_stack();
  switch (expr->type) {
    case AST_NUMBER:
      return (int16_t)(uint16_t)expr->as.number.int_val;
    case AST_VAR_ACCESS: {
      Symbol* g = find_global(expr->as.var.name);
      if (g && g->type && g->type->base == TYPE_ARRAY) {
        return (int16_t)(uint16_t)g->offset;
      }
      break;
    }
    case AST_CAST: {
      uint16_t v = (uint16_t)eval_const_expr(expr->as.single_expr.expr);
      TypeInfo* ct = expr->as.single_expr.var_type;
      if (ct && ct->base == TYPE_UINT8) return (int16_t)(v & 0xFF);
      return (int16_t)v;
    }
    case AST_UNARY_OP:
      if (expr->as.single_expr.op == TOK_MINUS) {
        return (int16_t)(-(uint16_t)eval_const_expr(expr->as.single_expr.expr));
      }
      if (expr->as.single_expr.op == TOK_NOT) {
        return eval_const_expr(expr->as.single_expr.expr) == 0 ? 1 : 0;
      }
      if (expr->as.single_expr.op == TOK_AMP) {
        ASTNode* sub = expr->as.single_expr.expr;
        if (sub->type == AST_VAR_ACCESS) {
          Symbol* g = find_global(sub->as.var.name);
          if (g) return (int16_t)(uint16_t)g->offset;
        } else if (sub->type == AST_UNARY_OP &&
                   sub->as.single_expr.op == TOK_STAR) {
          return eval_const_expr(sub->as.single_expr.expr);
        }
      }
      break;
    case AST_BINARY_OP: {
      int16_t l = eval_const_expr(expr->as.binary.left);
      int16_t r = eval_const_expr(expr->as.binary.right);
      uint16_t ul = (uint16_t)l;
      uint16_t ur = (uint16_t)r;
      TypeInfo* lt = get_expr_type(expr->as.binary.left);
      TypeInfo* rt = get_expr_type(expr->as.binary.right);
      bool unsig = is_unsigned_expr(expr->as.binary.left) ||
                   is_unsigned_expr(expr->as.binary.right);
      switch (expr->as.binary.op) {
        case TOK_PLUS:
          if (is_ptr_like(lt) && !is_ptr_like(rt)) {
            ur *= (uint16_t)get_pointee_stride(lt, expr->line);
          } else if (!is_ptr_like(lt) && is_ptr_like(rt)) {
            ul *= (uint16_t)get_pointee_stride(rt, expr->line);
          }
          return (int16_t)(ul + ur);
        case TOK_MINUS:
          if (is_ptr_like(lt) && !is_ptr_like(rt)) {
            ur *= (uint16_t)get_pointee_stride(lt, expr->line);
          } else if (is_ptr_like(lt) && is_ptr_like(rt)) {
            int stride = get_pointee_stride(lt, expr->line);
            return (int16_t)((int16_t)(ul - ur) / stride);
          }
          return (int16_t)(ul - ur);
        case TOK_STAR:
          return (int16_t)(ul * ur);
        case TOK_AMP:
          return (int16_t)(ul & ur);
        case TOK_BIT_OR:
          return (int16_t)(ul | ur);
        case TOK_BIT_XOR:
          return (int16_t)(ul ^ ur);
        case TOK_LSHIFT:
          return (int16_t)(ul << (ur & 15));
        case TOK_RSHIFT:
          return is_unsigned_expr(expr->as.binary.left)
                     ? (int16_t)(ul >> (ur & 15))
                     : (int16_t)(l >> (ur & 15));
        case TOK_EQ:
          return ul == ur;
        case TOK_NEQ:
          return ul != ur;
        case TOK_LT:
          return unsig ? (ul < ur) : (l < r);
        case TOK_GT:
          return unsig ? (ul > ur) : (l > r);
        case TOK_LE:
          return unsig ? (ul <= ur) : (l <= r);
        case TOK_GE:
          return unsig ? (ul >= ur) : (l >= r);
        case TOK_LOG_AND:
          return (ul != 0) && (ur != 0);
        case TOK_LOG_OR:
          return (ul != 0) || (ur != 0);
        default:
          break;
      }
      break;
    }
    default:
      break;
  }
  compiler_error(
      "Codegen error at line %d: global initializer must be a constant "
      "expression\n",
      expr->line
  );
}

static void append_global_init(uint16_t addr, uint16_t val, int elem_size) {
  if ((elem_size == 1 && (val & 0xFF) == 0) || (elem_size == 2 && val == 0)) {
    return;
  }
  GlobalInit* gi = (GlobalInit*)malloc(sizeof(GlobalInit));
  if (!gi) compiler_error("Error: Out of memory\n");
  gi->addr = addr;
  gi->value = val;
  gi->size = (uint8_t)elem_size;
  gi->next = NULL;
  GlobalInit** tail = &state.global_inits;
  while (*tail) tail = &(*tail)->next;
  *tail = gi;
}

static void visit_global_var_decl(ASTNode* node) {
  if (find_global(node->as.decl.name)) {
    compiler_error(
        "Codegen error at line %d: duplicate global variable '%s'\n",
        node->line, node->as.decl.name
    );
  }

  int size = get_type_size(node->as.decl.var_type, node->line);
  if ((uint32_t)state.next_global_addr + (uint32_t)size > AVR128DB28_SRAM_END) {
    compiler_error(
        "Codegen error at line %d: global variables exceed SRAM\n", node->line
    );
  }

  uint16_t addr = state.next_global_addr;
  state.next_global_addr += (uint16_t)size;

  Symbol* g = (Symbol*)malloc(sizeof(Symbol));
  if (!g) compiler_error("Error: Out of memory\n");
  g->name = intern_string(node->as.decl.name);
  g->offset = addr;
  g->type = ast_clone_type(node->as.decl.var_type);
  g->next = state.globals;
  state.globals = g;

  EMIT("%s = 0x%04X\n", g->name, addr);

  if (node->first_child) {
    TypeInfo* vt = node->as.decl.var_type;
    if (vt && vt->base == TYPE_ARRAY) {
      if (vt->ptr_to && vt->ptr_to->base == TYPE_STRUCT) {
        compiler_error(
            "Codegen error at line %d: struct array initializers not "
            "supported\n",
            node->line
        );
      }
      int elem_size = get_type_size(vt->ptr_to, node->line);
      int idx = 0;
      for (ASTNode* it = node->first_child; it != NULL; it = it->next_sibling) {
        if (idx >= vt->array_len) {
          compiler_error(
              "Codegen error at line %d: excess elements in array "
              "initializer\n",
              node->line
          );
        }
        uint16_t val = (uint16_t)eval_const_expr(it);
        append_global_init(
            (uint16_t)(addr + idx * elem_size), val, elem_size
        );
        idx++;
      }
    } else if (vt && vt->base == TYPE_STRUCT) {
      compiler_error(
          "Codegen error at line %d: struct global initializers not "
          "supported\n",
          node->line
      );
    } else {
      uint16_t val = (uint16_t)eval_const_expr(node->first_child);
      append_global_init(addr, val, size);
    }
  }
}

static void visit_var_decl(ASTNode* node) {
  if (!state.current_func_end_label) {
    visit_global_var_decl(node);
    return;
  }

  int size = get_type_size(node->as.decl.var_type, node->line);

  push_symbol(
      node->as.decl.name, state.stack_offset, node->as.decl.var_type, node->line
  );
  state.stack_offset += size;

  if (node->first_child) {
    visit(node->first_child);
  }
}

static void visit_var_access(ASTNode* node) {
  Symbol* s = find_symbol(node->as.var.name);
  if (s) {
    if (s->type && s->type->base == TYPE_ARRAY) {
      EMIT("    movw r24, r28\n");
      emit_add_word_reg(24, s->offset);
      return;
    }
    int size = scalar_size(s->type, node->line);
    if (s->offset + size - 1 <= 63) {
      if (size == 1) {
        EMIT("    ldd r24, Y+%d\n", s->offset);
        EMIT("    clr r25\n");
      } else {
        EMIT("    ldd r24, Y+%d\n", s->offset);
        EMIT("    ldd r25, Y+%d\n", s->offset + 1);
      }
    } else {
      EMIT("    movw r30, r28\n");
      emit_add_word_reg(30, s->offset);
      if (size == 1) {
        EMIT("    ld r24, Z\n");
        EMIT("    clr r25\n");
      } else {
        EMIT("    ld r24, Z\n");
        EMIT("    ldd r25, Z+1\n");
      }
    }
    return;
  }

  Symbol* g = find_global(node->as.var.name);
  if (!g) {
    compiler_error(
        "Codegen error at line %d: variable %s not found\n", node->line,
        node->as.var.name
    );
  }

  if (g->type && g->type->base == TYPE_ARRAY) {
    EMIT("    ldi r24, 0x%02X\n", g->offset & 0xFF);
    EMIT("    ldi r25, 0x%02X\n", (g->offset >> 8) & 0xFF);
    return;
  }
  int size = scalar_size(g->type, node->line);
  if (size == 1) {
    EMIT("    lds r24, 0x%04X\n", g->offset);
    EMIT("    clr r25\n");
  } else {
    EMIT("    lds r24, 0x%04X\n", g->offset);
    EMIT("    lds r25, 0x%04X\n", g->offset + 1);
  }
}

static TypeInfo* get_expr_type(ASTNode* node) {
  if (!node) return NULL;
  compiler_check_stack();
  switch (node->type) {
    case AST_VAR_ACCESS: {
      Symbol* s = find_symbol(node->as.var.name);
      if (s) return s->type;
      Symbol* g = find_global(node->as.var.name);
      if (g) return g->type;
      break;
    }
    case AST_CAST:
      return node->as.single_expr.var_type;
    case AST_FUNC_CALL: {
      FuncSig* f = find_func(node->as.call.name);
      return f ? f->ret_type : NULL;
    }
    case AST_MEMBER_ACCESS: {
      TypeInfo* t = get_expr_type(node->as.member.expr);
      if (t) {
        if (t->base == TYPE_STRUCT) {
          StructDef* sd = find_struct(t->struct_name);
          if (sd) {
            Member* m = find_member(sd, node->as.member.member_name);
            if (m) return m->type;
          }
        }
      }
      break;
    }
    case AST_UNARY_OP:
      if (node->as.single_expr.op == TOK_STAR) {
        TypeInfo* t = get_expr_type(node->as.single_expr.expr);
        if (t && (t->base == TYPE_POINTER || t->base == TYPE_ARRAY)) {
          return t->ptr_to;
        }
      }
      if (node->as.single_expr.op == TOK_INC ||
          node->as.single_expr.op == TOK_DEC) {
        return get_expr_type(node->as.single_expr.expr);
      }
      if (node->as.single_expr.op == TOK_AMP) {
        // Lazily cache `pointer to <operand type>` on the node; ast_free_node()
        // frees single_expr.var_type.
        if (!node->as.single_expr.var_type) {
          TypeInfo* inner = get_expr_type(node->as.single_expr.expr);
          if (inner) {
            TypeInfo* p = ast_create_type(TYPE_POINTER);
            p->ptr_to = ast_clone_type(inner);
            node->as.single_expr.var_type = p;
          }
        }
        return node->as.single_expr.var_type;
      }
      break;
    case AST_BINARY_OP: {
      TypeInfo* lt = get_expr_type(node->as.binary.left);
      TypeInfo* rt = get_expr_type(node->as.binary.right);
      if (node->as.binary.op == TOK_PLUS) {
        if (is_ptr_like(lt)) return lt;
        if (is_ptr_like(rt)) return rt;
      } else if (node->as.binary.op == TOK_MINUS) {
        if (is_ptr_like(lt) && !is_ptr_like(rt)) return lt;
      }
      break;
    }
    case AST_ASSIGN:
      return get_expr_type(node->as.binary.left);
    default:
      break;
  }
  return NULL;
}

static bool is_unsigned_expr(ASTNode* node) {
  if (!node) return false;
  compiler_check_stack();
  TypeInfo* t = get_expr_type(node);
  if (t) {
    // uint8_t (0..255) promotes to signed 16-bit int in C; uint16_t and
    // pointers/arrays require unsigned 16-bit comparisons.
    return t->base == TYPE_UINT16 || t->base == TYPE_POINTER ||
           t->base == TYPE_ARRAY;
  }
  switch (node->type) {
    case AST_NUMBER:
      return ((uint16_t)node->as.number.int_val & 0x8000U) != 0;
    case AST_UNARY_OP:
      if (node->as.single_expr.op == TOK_AMP) return true;
      if (node->as.single_expr.op == TOK_MINUS ||
          node->as.single_expr.op == TOK_INC ||
          node->as.single_expr.op == TOK_DEC) {
        return is_unsigned_expr(node->as.single_expr.expr);
      }
      return false;
    case AST_BINARY_OP:
      if (node->as.binary.op == TOK_MINUS &&
          is_ptr_like(get_expr_type(node->as.binary.left)) &&
          is_ptr_like(get_expr_type(node->as.binary.right))) {
        return false;  // ptr - ptr is signed ptrdiff_t
      }
      switch (node->as.binary.op) {
        case TOK_PLUS:
        case TOK_MINUS:
        case TOK_STAR:
        case TOK_AMP:
        case TOK_BIT_OR:
        case TOK_BIT_XOR:
          return is_unsigned_expr(node->as.binary.left) ||
                 is_unsigned_expr(node->as.binary.right);
        case TOK_LSHIFT:
        case TOK_RSHIFT:
          return is_unsigned_expr(node->as.binary.left);
        default:
          return false;
      }
    case AST_ASSIGN:
      return is_unsigned_expr(node->as.binary.left);
    default:
      return false;
  }
}

static void emit_comparison(bool swap_operands, const char* branch_op) {
  int l_true = next_label();
  int l_done = next_label();
  if (swap_operands) {
    EMIT("    cp r22, r24\n");
    EMIT("    cpc r23, r25\n");
  } else {
    EMIT("    cp r24, r22\n");
    EMIT("    cpc r25, r23\n");
  }
  EMIT("    %s .L%d\n", branch_op, l_true);
  EMIT("    ldi r24, 0\n");
  EMIT("    rjmp .L%d\n", l_done);
  EMIT(".L%d:\n", l_true);
  EMIT("    ldi r24, 1\n");
  EMIT(".L%d:\n", l_done);
  EMIT("    clr r25\n");
}

static void visit_lvalue(ASTNode* node) {
  compiler_check_stack();
  if (node->type == AST_VAR_ACCESS) {
    Symbol* s = find_symbol(node->as.var.name);
    if (s) {
      EMIT("    movw r30, r28\n");
      emit_add_word_reg(30, s->offset);
    } else {
      Symbol* g = find_global(node->as.var.name);
      if (!g) {
        compiler_error(
            "Codegen error at line %d: variable %s not found\n", node->line,
            node->as.var.name
        );
      }
      EMIT("    ldi r30, 0x%02X\n", g->offset & 0xFF);
      EMIT("    ldi r31, 0x%02X\n", (g->offset >> 8) & 0xFF);
    }
  } else if (
      node->type == AST_UNARY_OP && node->as.single_expr.op == TOK_STAR
  ) {
    visit(node->as.single_expr.expr);
    EMIT("    movw r30, r24\n");
  } else if (node->type == AST_MEMBER_ACCESS) {
    TypeInfo* t = get_expr_type(node->as.member.expr);
    if (!t || t->base != TYPE_STRUCT) {
      compiler_error(
          "Codegen error at line %d: member '%s' of non-struct (use "
          "(*p).%s for pointers)\n",
          node->line, node->as.member.member_name, node->as.member.member_name
      );
    }
    StructDef* sd = find_struct(t->struct_name);
    Member* m = sd ? find_member(sd, node->as.member.member_name) : NULL;
    if (!m) {
      compiler_error(
          "Codegen error at line %d: struct %s has no member '%s'\n",
          node->line, t->struct_name, node->as.member.member_name
      );
    }
    visit_lvalue(node->as.member.expr);  // Get base address in Z
    emit_add_word_reg(30, m->offset);
  } else {
    compiler_error(
        "Codegen error at line %d: expression is not assignable\n", node->line
    );
  }
}

static void visit_assign(ASTNode* node) {
  visit(node->as.binary.right);  // Result in r24:r25
  EMIT("    push r24\n");
  EMIT("    push r25\n");

  visit_lvalue(node->as.binary.left);  // Address in Z (r30:r31)

  EMIT("    pop r25\n");
  EMIT("    pop r24\n");

  int size = scalar_size(get_expr_type(node->as.binary.left), node->line);
  if (size == 1) {
    EMIT("    st Z, r24\n");
    EMIT("    clr r25\n");
  } else {
    EMIT("    st Z, r24\n");
    EMIT("    std Z+1, r25\n");
  }
}

static void visit_unary_op(ASTNode* node) {
  if (node->as.single_expr.op == TOK_STAR) {
    visit(node->as.single_expr.expr);  // address in r24:r25
    EMIT("    movw r30, r24\n");
    TypeInfo* t = get_expr_type(node);
    if (t && t->base == TYPE_ARRAY) return;  // *&arr decays to &arr[0]
    int size = scalar_size(t, node->line);
    if (size == 1) {
      EMIT("    ld r24, Z\n");
      EMIT("    clr r25\n");
    } else {
      EMIT("    ld r24, Z\n");
      EMIT("    ldd r25, Z+1\n");
    }
  } else if (node->as.single_expr.op == TOK_AMP) {
    visit_lvalue(node->as.single_expr.expr);
    EMIT("    movw r24, r30\n");
  } else if (
      node->as.single_expr.op == TOK_INC || node->as.single_expr.op == TOK_DEC
  ) {
    visit_lvalue(node->as.single_expr.expr);  // address in Z
    TypeInfo* t = get_expr_type(node->as.single_expr.expr);
    if (t && t->base == TYPE_ARRAY) {
      compiler_error(
          "Codegen error at line %d: cannot increment/decrement array\n",
          node->line
      );
    }
    int size = scalar_size(t, node->line);
    if (size == 1) {
      EMIT("    ld r24, Z\n");
      if (node->as.single_expr.op == TOK_INC)
        EMIT("    inc r24\n");
      else
        EMIT("    dec r24\n");
      EMIT("    st Z, r24\n");
      EMIT("    clr r25\n");
    } else {
      int step = (t && t->base == TYPE_POINTER)
                     ? get_pointee_stride(t, node->line)
                     : 1;
      EMIT("    ld r24, Z\n");
      EMIT("    ldd r25, Z+1\n");
      emit_add_word_reg(
          24, node->as.single_expr.op == TOK_INC ? step : -step
      );
      EMIT("    st Z, r24\n");
      EMIT("    std Z+1, r25\n");
    }
  } else if (node->as.single_expr.op == TOK_MINUS) {
    visit(node->as.single_expr.expr);
    EMIT("    com r25\n");
    EMIT("    neg r24\n");
    EMIT("    sbci r25, 0xFF\n");
  } else if (node->as.single_expr.op == TOK_NOT) {
    visit(node->as.single_expr.expr);
    int l_true = next_label();
    int l_done = next_label();
    EMIT("    or r24, r25\n");
    EMIT("    breq .L%d\n", l_true);
    EMIT("    ldi r24, 0\n");
    EMIT("    rjmp .L%d\n", l_done);
    EMIT(".L%d:\n", l_true);
    EMIT("    ldi r24, 1\n");
    EMIT(".L%d:\n", l_done);
    EMIT("    clr r25\n");
  } else {
    compiler_error(
        "Codegen error at line %d: unsupported unary operator %s\n", node->line,
        lexer_token_type_name(node->as.single_expr.op)
    );
  }
}

static void visit_cast(ASTNode* node) {
  visit(node->as.single_expr.expr);
  TypeInfo* ct = node->as.single_expr.var_type;
  if (ct && ct->base == TYPE_UINT8) {
    EMIT("    clr r25\n");
  }
}

static void visit_if(ASTNode* node) {
  int l_end = next_label();
  int l_else = node->as.if_stmt.else_branch ? next_label() : l_end;

  visit(node->as.if_stmt.cond);
  EMIT("    or r24, r25\n");
  EMIT("    brne .+2\n");
  EMIT("    rjmp .L%d\n", l_else);

  visit(node->as.if_stmt.then_branch);

  if (node->as.if_stmt.else_branch) {
    EMIT("    rjmp .L%d\n", l_end);
    EMIT(".L%d:\n", l_else);
    visit(node->as.if_stmt.else_branch);
  }
  EMIT(".L%d:\n", l_end);
}

static void visit_while(ASTNode* node) {
  int l_start = next_label();
  int l_end = next_label();

  EMIT(".L%d:\n", l_start);
  visit(node->as.loop.cond);
  EMIT("    or r24, r25\n");
  EMIT("    brne .+2\n");
  EMIT("    rjmp .L%d\n", l_end);

  visit(node->as.loop.body);
  EMIT("    rjmp .L%d\n", l_start);
  EMIT(".L%d:\n", l_end);
}

static void visit_for(ASTNode* node) {
  Symbol* saved_symbols = state.symbols;
  int saved_stack_offset = state.stack_offset;
  state.scope_depth++;

  if (node->as.loop.init) visit(node->as.loop.init);

  int l_start = next_label();
  int l_end = next_label();

  EMIT(".L%d:\n", l_start);
  if (node->as.loop.cond) {
    visit(node->as.loop.cond);
    EMIT("    or r24, r25\n");
    EMIT("    brne .+2\n");
    EMIT("    rjmp .L%d\n", l_end);
  }

  visit(node->as.loop.body);
  if (node->as.loop.inc) visit(node->as.loop.inc);

  EMIT("    rjmp .L%d\n", l_start);
  EMIT(".L%d:\n", l_end);

  pop_symbols_until(saved_symbols);
  state.stack_offset = saved_stack_offset;
  state.scope_depth--;
}

static void emit_scale_reg_pair(int reg_lo, int stride) {
  if (stride <= 1) return;
  if (stride == 2) {
    EMIT("    lsl r%d\n", reg_lo);
    EMIT("    rol r%d\n", reg_lo + 1);
    return;
  }
  if (stride == 4) {
    EMIT("    lsl r%d\n", reg_lo);
    EMIT("    rol r%d\n", reg_lo + 1);
    EMIT("    lsl r%d\n", reg_lo);
    EMIT("    rol r%d\n", reg_lo + 1);
    return;
  }
  EMIT("    ldi r20, 0x%02X\n", stride & 0xFF);
  EMIT("    ldi r21, 0x%02X\n", (stride >> 8) & 0xFF);
  EMIT("    mul r%d, r20\n", reg_lo);
  EMIT("    movw r18, r0\n");
  EMIT("    mul r%d, r21\n", reg_lo);
  EMIT("    add r19, r0\n");
  EMIT("    mul r%d, r20\n", reg_lo + 1);
  EMIT("    add r19, r0\n");
  EMIT("    movw r%d, r18\n", reg_lo);
  EMIT("    clr r1\n");
}

static void visit_binary_op(ASTNode* node) {
  if (node->as.binary.op == TOK_LOG_AND) {
    int l_false = next_label();
    int l_done = next_label();
    visit(node->as.binary.left);
    EMIT("    or r24, r25\n");
    EMIT("    brne .+2\n");
    EMIT("    rjmp .L%d\n", l_false);
    visit(node->as.binary.right);
    EMIT("    or r24, r25\n");
    EMIT("    brne .+2\n");
    EMIT("    rjmp .L%d\n", l_false);
    EMIT("    ldi r24, 1\n");
    EMIT("    rjmp .L%d\n", l_done);
    EMIT(".L%d:\n", l_false);
    EMIT("    ldi r24, 0\n");
    EMIT(".L%d:\n", l_done);
    EMIT("    clr r25\n");
    return;
  }

  if (node->as.binary.op == TOK_LOG_OR) {
    int l_true = next_label();
    int l_done = next_label();
    visit(node->as.binary.left);
    EMIT("    or r24, r25\n");
    EMIT("    breq .+2\n");
    EMIT("    rjmp .L%d\n", l_true);
    visit(node->as.binary.right);
    EMIT("    or r24, r25\n");
    EMIT("    breq .+2\n");
    EMIT("    rjmp .L%d\n", l_true);
    EMIT("    ldi r24, 0\n");
    EMIT("    rjmp .L%d\n", l_done);
    EMIT(".L%d:\n", l_true);
    EMIT("    ldi r24, 1\n");
    EMIT(".L%d:\n", l_done);
    EMIT("    clr r25\n");
    return;
  }

  visit(node->as.binary.right);
  EMIT("    push r24\n");
  EMIT("    push r25\n");

  visit(node->as.binary.left);
  EMIT("    pop r23\n");  // Right high
  EMIT("    pop r22\n");  // Right low

  switch (node->as.binary.op) {
    case TOK_PLUS: {
      TypeInfo* lt = get_expr_type(node->as.binary.left);
      TypeInfo* rt = get_expr_type(node->as.binary.right);
      if (is_ptr_like(lt) && is_ptr_like(rt)) {
        compiler_error(
            "Codegen error at line %d: cannot add two pointers\n", node->line
        );
      }
      if (is_ptr_like(lt)) {
        emit_scale_reg_pair(22, get_pointee_stride(lt, node->line));
      } else if (is_ptr_like(rt)) {
        emit_scale_reg_pair(24, get_pointee_stride(rt, node->line));
      }
      EMIT("    add r24, r22\n");
      EMIT("    adc r25, r23\n");
      break;
    }
    case TOK_MINUS: {
      TypeInfo* lt = get_expr_type(node->as.binary.left);
      TypeInfo* rt = get_expr_type(node->as.binary.right);
      if (!is_ptr_like(lt) && is_ptr_like(rt)) {
        compiler_error(
            "Codegen error at line %d: cannot subtract pointer from integer\n",
            node->line
        );
      }
      if (is_ptr_like(lt) && !is_ptr_like(rt)) {
        emit_scale_reg_pair(22, get_pointee_stride(lt, node->line));
        EMIT("    sub r24, r22\n");
        EMIT("    sbc r25, r23\n");
      } else if (is_ptr_like(lt) && is_ptr_like(rt)) {
        int stride = get_pointee_stride(lt, node->line);
        if ((stride & (stride - 1)) != 0) {
          compiler_error(
              "Codegen error at line %d: pointer subtraction for size %d "
              "requires division\n",
              node->line, stride
          );
        }
        EMIT("    sub r24, r22\n");
        EMIT("    sbc r25, r23\n");
        for (int s = stride; s > 1; s >>= 1) {
          EMIT("    asr r25\n");
          EMIT("    ror r24\n");
        }
      } else {
        EMIT("    sub r24, r22\n");
        EMIT("    sbc r25, r23\n");
      }
      break;
    }
    case TOK_STAR:
      EMIT("    mul r24, r22\n");
      EMIT("    movw r18, r0\n");
      EMIT("    mul r24, r23\n");
      EMIT("    add r19, r0\n");
      EMIT("    mul r25, r22\n");
      EMIT("    add r19, r0\n");
      EMIT("    movw r24, r18\n");
      EMIT("    clr r1\n");
      break;
    case TOK_AMP:
      EMIT("    and r24, r22\n");
      EMIT("    and r25, r23\n");
      break;
    case TOK_BIT_OR:
      EMIT("    or r24, r22\n");
      EMIT("    or r25, r23\n");
      break;
    case TOK_BIT_XOR:
      EMIT("    eor r24, r22\n");
      EMIT("    eor r25, r23\n");
      break;
    case TOK_LSHIFT: {
      int l_loop = next_label();
      int l_done = next_label();
      EMIT("    tst r22\n");
      EMIT("    breq .L%d\n", l_done);
      EMIT(".L%d:\n", l_loop);
      EMIT("    lsl r24\n");
      EMIT("    rol r25\n");
      EMIT("    dec r22\n");
      EMIT("    brne .L%d\n", l_loop);
      EMIT(".L%d:\n", l_done);
      break;
    }
    case TOK_RSHIFT: {
      // uint8_t promotes to int but always has r25 == 0, so asr == lsr there.
      bool is_unsigned = is_unsigned_expr(node->as.binary.left);
      int l_loop = next_label();
      int l_done = next_label();
      EMIT("    tst r22\n");
      EMIT("    breq .L%d\n", l_done);
      EMIT(".L%d:\n", l_loop);
      EMIT("    %s r25\n", is_unsigned ? "lsr" : "asr");
      EMIT("    ror r24\n");
      EMIT("    dec r22\n");
      EMIT("    brne .L%d\n", l_loop);
      EMIT(".L%d:\n", l_done);
      break;
    }
    case TOK_LT:
    case TOK_GT:
    case TOK_LE:
    case TOK_GE: {
      bool unsig = is_unsigned_expr(node->as.binary.left) ||
                   is_unsigned_expr(node->as.binary.right);
      bool swap =
          (node->as.binary.op == TOK_GT || node->as.binary.op == TOK_LE);
      bool ge_or_le =
          (node->as.binary.op == TOK_GE || node->as.binary.op == TOK_LE);
      const char* br =
          ge_or_le ? (unsig ? "brsh" : "brge") : (unsig ? "brlo" : "brlt");
      emit_comparison(swap, br);
      break;
    }
    case TOK_EQ:
      emit_comparison(false, "breq");
      break;
    case TOK_NEQ:
      emit_comparison(false, "brne");
      break;
    default:
      compiler_error(
          "Codegen error at line %d: unsupported binary operator %s\n",
          node->line, lexer_token_type_name(node->as.binary.op)
      );
  }
}

static void visit_block_contents(ASTNode* node) {
  ASTNode* child = node->first_child;
  while (child) {
    visit(child);
    child = child->next_sibling;
  }
}

static void visit_block(ASTNode* node) {
  Symbol* saved_symbols = state.symbols;
  int saved_stack_offset = state.stack_offset;
  state.scope_depth++;
  visit_block_contents(node);
  pop_symbols_until(saved_symbols);
  state.stack_offset = saved_stack_offset;
  state.scope_depth--;
}

static void visit_number(ASTNode* node) {
  EMIT("    ldi r24, 0x%02X\n", node->as.number.int_val & 0xFF);
  EMIT("    ldi r25, 0x%02X\n", (node->as.number.int_val >> 8) & 0xFF);
}

static void visit_return(ASTNode* node) {
  if (node->as.single_expr.expr) {
    if (state.current_func_return_type &&
        state.current_func_return_type->base == TYPE_VOID) {
      compiler_error(
          "Codegen error at line %d: void function cannot return a value\n",
          node->line
      );
    }
    visit(node->as.single_expr.expr);
    if (state.current_func_return_type &&
        state.current_func_return_type->base == TYPE_UINT8) {
      EMIT("    clr r25\n");
    }
  }
  EMIT("    rjmp %s\n", state.current_func_end_label);
}

static void visit_expr_stmt(ASTNode* node) {
  if (node->as.single_expr.expr) visit(node->as.single_expr.expr);
}

static void visit_asm(ASTNode* node) {
  // Emit "a\n\tb" as separate lines: the on-chip assembler handles one
  // instruction per emit callback.
  const char* p = node->as.inline_asm.asm_text;
  while (p && *p) {
    while (*p == '\t' || *p == ' ') p++;
    const char* nl = strchr(p, '\n');
    int len = nl ? (int)(nl - p) : (int)strlen(p);
    // Built by hand: avr-libc's printf doesn't support "%.*s".
    if (len > 0) {
      if (len > (int)sizeof(emit_buf) - 6) {
        compiler_error(
            "Codegen error at line %d: inline asm line too long\n", node->line
        );
      }
      memcpy(emit_buf, "    ", 4);
      memcpy(emit_buf + 4, p, len);
      emit_buf[4 + len] = '\n';
      emit_buf[5 + len] = '\0';
      if (emit_cb) emit_cb(emit_buf);
    }
    p = nl ? nl + 1 : NULL;
  }
}

static void visit_func_call(ASTNode* node) {
  FuncSig* sig = find_func(node->as.call.name);
  ASTNode* arg = node->first_child;
  int num_args = 0;
  for (ASTNode* a = arg; a != NULL; a = a->next_sibling) num_args++;
  if (sig && sig->num_params != num_args) {
    compiler_error(
        "Codegen error at line %d: %s expects %d argument(s), got %d\n",
        node->line, node->as.call.name, sig->num_params, num_args
    );
  }
  num_args = 0;
  while (arg) {
    visit(arg);
    EMIT("    push r24\n");
    EMIT("    push r25\n");
    num_args++;
    arg = arg->next_sibling;
  }

  for (int i = num_args - 1; i >= 0; i--) {
    int reg = 24 - (i * 2);
    if (reg < 8) {
      compiler_error(
          "Codegen error at line %d: Too many arguments for %s\n", node->line,
          node->as.call.name
      );
    }
    EMIT("    pop r%d\n", reg + 1);
    EMIT("    pop r%d\n", reg);
  }

  EMIT("    call %s\n", node->as.call.name);
}

static void visit(ASTNode* node) {
  if (!node) return;
  compiler_check_stack();
  switch (node->type) {
    case AST_PROGRAM:
      visit_program(node);
      break;
    case AST_FUNC_DECL:
      visit_func_decl(node);
      break;
    case AST_VAR_DECL:
      visit_var_decl(node);
      break;
    case AST_BLOCK:
      visit_block(node);
      break;
    case AST_EXPR_STMT:
      visit_expr_stmt(node);
      break;
    case AST_ASM:
      visit_asm(node);
      break;
    case AST_IF:
      visit_if(node);
      break;
    case AST_WHILE:
      visit_while(node);
      break;
    case AST_FOR:
      visit_for(node);
      break;
    case AST_RETURN:
      visit_return(node);
      break;
    case AST_ASSIGN:
      visit_assign(node);
      break;
    case AST_MEMBER_ACCESS: {
      visit_lvalue(node);
      TypeInfo* t = get_expr_type(node);
      if (t && t->base == TYPE_ARRAY) {
        EMIT("    movw r24, r30\n");
        break;
      }
      if (scalar_size(t, node->line) == 1) {
        EMIT("    ld r24, Z\n");
        EMIT("    clr r25\n");
      } else {
        EMIT("    ld r24, Z\n");
        EMIT("    ldd r25, Z+1\n");
      }
      break;
    }
    case AST_UNARY_OP:
      visit_unary_op(node);
      break;
    case AST_CAST:
      visit_cast(node);
      break;
    case AST_VAR_ACCESS:
      visit_var_access(node);
      break;
    case AST_NUMBER:
      visit_number(node);
      break;
    case AST_BINARY_OP:
      visit_binary_op(node);
      break;
    case AST_STRUCT_DECL:
      visit_struct_decl(node);
      break;
    case AST_FUNC_CALL:
      visit_func_call(node);
      break;
    default:
      compiler_error(
          "Codegen: Unsupported node type %d (line %d)\n", node->type,
          node->line
      );
  }
}

void codegen_cleanup(void) {
  clear_symbols();
  clear_globals();
  state.current_func_end_label = NULL;
  state.current_func_return_type = NULL;

  StructDef* sd = state.structs;
  while (sd) {
    StructDef* next_sd = sd->next;
    Member* m = sd->members;
    while (m) {
      Member* next_m = m->next;
      ast_free_type(m->type);
      free(m);
      m = next_m;
    }
    free(sd);
    sd = next_sd;
  }
  state.structs = NULL;
}

void codegen_prologue(void) {
  codegen_cleanup();
  state.label_count = 0;
  state.next_global_addr = AVR128DB28_SRAM_START;
  state.current_func_end_label = NULL;
  state.defined_vectors = 0;

  EMIT("; Interrupt Vector Table\n");
  EMIT("    jmp __init\n");
  for (int i = 1; i < AVR128DB28_NUM_VECTORS; i++) {
    EMIT("    jmp __vector_%d\n", i);
  }
  EMIT("__bad_interrupt:\n");
  EMIT("    reti\n\n");

  EMIT("__init:\n");
  EMIT("    clr r1\n");
  EMIT("    out 0x3F, r1 ; SREG\n");
  EMIT("; Setup Stack Pointer\n");
  EMIT("    ldi r28, 0xFF\n");
  EMIT("    ldi r29, 0x7F\n");
  EMIT("    out 0x3D, r28 ; SPL\n");
  EMIT("    out 0x3E, r29 ; SPH\n\n");

  EMIT("; Clear .bss\n");
  EMIT("    ldi r26, 0x%02X\n", AVR128DB28_SRAM_START & 0xFF);
  EMIT("    ldi r27, 0x%02X\n", (AVR128DB28_SRAM_START >> 8) & 0xFF);
  EMIT("    ldi r24, lo8(__bss_end)\n");
  EMIT("    ldi r25, hi8(__bss_end)\n");
  int l_bss_loop = next_label();
  int l_bss_done = next_label();
  EMIT(".L%d:\n", l_bss_loop);
  EMIT("    cp r26, r24\n");
  EMIT("    cpc r27, r25\n");
  EMIT("    breq .L%d\n", l_bss_done);
  EMIT("    st X+, r1\n");
  EMIT("    rjmp .L%d\n", l_bss_loop);
  EMIT(".L%d:\n", l_bss_done);

  EMIT("    call __global_init\n");
  EMIT("    call main\n");
  EMIT(".L_inf_loop:\n");
  EMIT("    rjmp .L_inf_loop\n\n");
}

void codegen_epilogue(void) {
  EMIT("__bss_end = 0x%04X\n", state.next_global_addr);
  EMIT("__global_init:\n");
  for (GlobalInit* gi = state.global_inits; gi != NULL; gi = gi->next) {
    EMIT("    ldi r24, 0x%02X\n", gi->value & 0xFF);
    EMIT("    sts 0x%04X, r24\n", gi->addr);
    if (gi->size == 2) {
      EMIT("    ldi r24, 0x%02X\n", (gi->value >> 8) & 0xFF);
      EMIT("    sts 0x%04X, r24\n", gi->addr + 1);
    }
  }
  EMIT("    ret\n\n");

  for (int i = 1; i < AVR128DB28_NUM_VECTORS; i++) {
    if (!(state.defined_vectors & (1ULL << i))) {
      EMIT(".set __vector_%d, __bad_interrupt\n", i);
    }
  }
}

void codegen_top_level(ASTNode* node) { visit(node); }

void codegen(ASTNode* node) {
  codegen_prologue();
  if (node && node->type == AST_PROGRAM) {
    ASTNode* child = node->first_child;
    while (child) {
      visit(child);
      child = child->next_sibling;
    }
  } else {
    visit(node);
  }
  codegen_epilogue();
}
