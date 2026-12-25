#include "dasm.h"

#include <ctype.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum {
  ASM_TOK_EOF,
  ASM_TOK_LABEL,
  ASM_TOK_IDENTIFIER,
  ASM_TOK_NUMBER,
  ASM_TOK_COMMA,
  ASM_TOK_PLUS,
  ASM_TOK_MINUS,
  ASM_TOK_DIRECTIVE,
  ASM_TOK_NEWLINE,
  ASM_TOK_LPAREN,
  ASM_TOK_RPAREN,
  ASM_TOK_EQUALS
} AsmTokenType;

typedef struct {
  AsmTokenType type;
  char text[32];
  int32_t value;
} AsmToken;

typedef struct Symbol {
  struct Symbol* next;
  uint32_t address;
  char name[];
} Symbol;

typedef struct Fixup {
  struct Fixup* next;
  uint32_t patch_address;
  uint32_t resolved_target;
  uint8_t type;
  uint8_t has_resolved;
  char name[];
} Fixup;

static Symbol* symbols = NULL;
static Fixup* fixups = NULL;
static uint32_t dasm_pc = 0;
static uint32_t dasm_base = 0;
static uint32_t active_page_offset = 0;
static uint8_t* active_page_buf = NULL;
// Set when a symbol or fixup could not be allocated; dasm_emit() then fails
// instead of silently dropping it (which later shows up as bogus
// "undefined symbol" errors or, worse, unpatched code).
static bool dasm_oom = false;
static bool dasm_local_err = false;

static bool is_local_label(const char* name) {
  return name[0] == '.' && name[1] == 'L';
}

void dasm_add_symbol(const char* name, uint32_t address) {
  Symbol* s = (Symbol*)malloc(sizeof(Symbol) + strlen(name) + 1);
  if (!s) {
    dasm_oom = true;
    return;
  }
  strcpy(s->name, name);
  s->address = address;
  s->next = symbols;
  symbols = s;
}

static void add_fixup(const char* name, uint32_t patch_address, uint8_t type) {
  Fixup* f = (Fixup*)malloc(sizeof(Fixup) + strlen(name) + 1);
  if (!f) {
    dasm_oom = true;
    return;
  }
  strcpy(f->name, name);
  f->patch_address = patch_address;
  f->resolved_target = 0;
  f->type = type;
  f->has_resolved = 0;
  f->next = fixups;
  fixups = f;
}

static uint32_t find_symbol(const char* name);

static int patch_single_word_fixup(
    const Fixup* f, uint32_t address, uint8_t* word_bytes
) {
  uint16_t op = word_bytes[0] | ((uint16_t)word_bytes[1] << 8);
  int status = 0;
  if (f->type == 0) {  // RJMP/RCALL (12-bit relative)
    int32_t diff = (int32_t)(address - (f->patch_address + 2));
    int32_t k = diff / 2;
    if (k < -2048 || k > 2047) {
      fprintf(
          stderr,
          "Assembler error: relative jump to '%s' out of range (%ld)\n",
          f->name, (long)k
      );
      status = -1;
    }
    op |= ((uint16_t)k & 0x0FFF);
  } else if (f->type == 1) {  // Conditional branch (7-bit relative)
    int32_t diff = (int32_t)(address - (f->patch_address + 2));
    int32_t k = diff / 2;
    if (k < -64 || k > 63) {
      fprintf(
          stderr, "Assembler error: branch to '%s' out of range (%ld)\n",
          f->name, (long)k
      );
      status = -1;
    }
    op |= (((uint16_t)k & 0x7F) << 3);
  } else if (f->type == 2) {  // LDI LO8
    uint8_t k = address & 0xFF;
    op |= ((k & 0xF0) << 4) | (k & 0x0F);
  } else if (f->type == 3) {  // LDI HI8
    uint8_t k = (address >> 8) & 0xFF;
    op |= ((k & 0xF0) << 4) | (k & 0x0F);
  } else if (f->type == 4) {  // LDI PM_LO8
    int32_t rel = (int32_t)(address - (f->patch_address - 4)) / 2;
    uint8_t k = (uint32_t)rel & 0xFF;
    op |= ((k & 0xF0) << 4) | (k & 0x0F);
  } else if (f->type == 5) {  // LDI PM_HI8
    int32_t rel = (int32_t)(address - (f->patch_address - 6)) / 2;
    uint8_t k = ((uint32_t)rel >> 8) & 0xFF;
    op |= ((k & 0xF0) << 4) | (k & 0x0F);
  }
  word_bytes[0] = op & 0xFF;
  word_bytes[1] = (op >> 8) & 0xFF;
  return status;
}

// Resolves pending fixups targeting a newly defined local `.L*` label. If a
// fixup sits in the currently open 512-byte RAM page buffer, it is patched in
// place and freed immediately (avoiding both heap retention and a later flash
// page rewrite).
static void resolve_local_label_fixups(const char* name, uint32_t address) {
  Fixup** curr = &fixups;
  while (*curr) {
    Fixup* f = *curr;
    if (!f->has_resolved && strcmp(f->name, name) == 0) {
      if (active_page_buf != NULL && f->type != 6 &&
          (f->patch_address & ~(uint32_t)511) == active_page_offset) {
        uint32_t off = f->patch_address - active_page_offset;
        if (patch_single_word_fixup(f, address, &active_page_buf[off]) < 0) {
          dasm_local_err = true;
        }
        *curr = f->next;
        free(f);
        continue;
      }
      f->resolved_target = address;
      f->has_resolved = 1;
    }
    curr = &f->next;
  }
}

void dasm_flush_locals(void) {
  Symbol** curr = &symbols;
  while (*curr) {
    Symbol* s = *curr;
    if (is_local_label(s->name)) {
      *curr = s->next;
      free(s);
    } else {
      curr = &s->next;
    }
  }
}

int dasm_apply_fixups(
    dasm_read_page_fn read_page, dasm_write_page_fn write_page
) {
  Fixup* f = fixups;
  uint8_t page_buf[512];
  uint32_t current_page = 0xFFFFFFFF;
  bool page_dirty = false;
  int status = 0;

  while (f) {
    uint32_t address;
    if (f->has_resolved) {
      address = f->resolved_target;
    } else if (strcmp(f->name, ".") == 0) {
      address = f->patch_address + 2;
    } else {
      address = find_symbol(f->name);
      if (address == 0xFFFFFFFF && strncmp(f->name, "__vector_", 9) == 0) {
        address = find_symbol("__bad_interrupt");
      }
    }

#define SELECT_PAGE(addr)                       \
  do {                                          \
    uint32_t _p = (addr) & ~(uint32_t)511;               \
    if (_p != current_page) {                   \
      if (page_dirty && write_page) {           \
        write_page(current_page, page_buf);     \
      }                                         \
      current_page = _p;                        \
      if (read_page) {                          \
        read_page(current_page, page_buf);      \
      }                                         \
      page_dirty = false;                       \
    }                                           \
  } while (0)

    if (address != 0xFFFFFFFF) {
      if (f->type == 6) {  // 22-bit absolute JMP/CALL (4 bytes, may span pages)
        uint32_t abs_byte = dasm_base + address;
        if ((abs_byte & 1U) != 0 || abs_byte >= (1UL << 23)) {
          fprintf(
              stderr,
              "Assembler error: call/jmp target '%s' (0x%lX) out of range\n",
              f->name, (unsigned long)abs_byte
          );
          status = -1;
        }
        uint32_t k = abs_byte >> 1;
        SELECT_PAGE(f->patch_address);
        uint32_t off0 = f->patch_address - current_page;
        uint16_t w0 = page_buf[off0] | ((uint16_t)page_buf[off0 + 1] << 8);
        w0 |= (uint16_t)((((k >> 17) & 0x1FU) << 4) | ((k >> 16) & 0x01U));
        page_buf[off0] = w0 & 0xFF;
        page_buf[off0 + 1] = (w0 >> 8) & 0xFF;
        page_dirty = true;

        SELECT_PAGE(f->patch_address + 2);
        uint32_t off1 = (f->patch_address + 2) - current_page;
        page_buf[off1] = k & 0xFF;
        page_buf[off1 + 1] = (k >> 8) & 0xFF;
        page_dirty = true;
      } else {
        SELECT_PAGE(f->patch_address);
        uint32_t page_off = f->patch_address - current_page;
        if (patch_single_word_fixup(f, address, &page_buf[page_off]) < 0) {
          status = -1;
        }
        page_dirty = true;
      }
#undef SELECT_PAGE
    } else {
      fprintf(stderr, "Assembler error: undefined symbol '%s'\n", f->name);
      status = -1;
    }
    f = f->next;
  }

  if (page_dirty && write_page) {
    write_page(current_page, page_buf);
  }
  return status;
}

static uint32_t find_symbol(const char* name) {
  Symbol* s = symbols;
  while (s) {
    if (strcmp(s->name, name) == 0) return s->address;
    s = s->next;
  }
  return 0xFFFFFFFF;
}

static AsmToken next_asm_token(const char** src) {
  while (**src && isspace((unsigned char)**src) && **src != '\n') (*src)++;
  AsmToken t = {ASM_TOK_EOF, "", 0};
  if (**src == '\0') return t;
  if (**src == '\n') {
    t.type = ASM_TOK_NEWLINE;
    (*src)++;
    return t;
  }
  if (**src == ';') {
    while (**src != '\n' && **src != '\0') (*src)++;
    return next_asm_token(src);
  }
  if (**src == '/' && *(*src + 1) == '*') {
    (*src) += 2;
    while (**src && !(**src == '*' && *(*src + 1) == '/')) (*src)++;
    if (**src) (*src) += 2;
    return next_asm_token(src);
  }

  const char* start = *src;
  if (**src == '.') {
    (*src)++;
    while (isalnum((unsigned char)**src) || **src == '_') (*src)++;
    int len = (int)(*src - start);
    if (len > 31) len = 31;
    memcpy(t.text, start, len);
    t.text[len] = '\0';
    if (**src == ':') {
      t.type = ASM_TOK_LABEL;
      (*src)++;
      return t;
    }
    t.type =
        (len >= 2 && t.text[1] == 'L') ? ASM_TOK_IDENTIFIER : ASM_TOK_DIRECTIVE;
    return t;
  }
  if (isalpha((unsigned char)**src) || **src == '_') {
    while (isalnum((unsigned char)**src) || **src == '_') (*src)++;
    int len = (int)(*src - start);
    if (len > 31) len = 31;
    memcpy(t.text, start, len);
    t.text[len] = '\0';
    if (**src == ':') {
      t.type = ASM_TOK_LABEL;
      (*src)++;
      return t;
    }
    t.type = ASM_TOK_IDENTIFIER;
    return t;
  }
  if (isdigit((unsigned char)**src)) {
    t.type = ASM_TOK_NUMBER;
    t.value = (int32_t)strtol(start, (char**)src, 0);
    return t;
  }
  if (**src == ',') {
    t.type = ASM_TOK_COMMA;
    (*src)++;
    return t;
  }
  if (**src == '+') {
    t.type = ASM_TOK_PLUS;
    (*src)++;
    return t;
  }
  if (**src == '-') {
    t.type = ASM_TOK_MINUS;
    (*src)++;
    return t;
  }
  if (**src == '(') {
    t.type = ASM_TOK_LPAREN;
    (*src)++;
    return t;
  }
  if (**src == ')') {
    t.type = ASM_TOK_RPAREN;
    (*src)++;
    return t;
  }
  if (**src == '=') {
    t.type = ASM_TOK_EQUALS;
    (*src)++;
    return t;
  }
  (*src)++;
  return next_asm_token(src);
}

static int get_reg(const char* text) {
  if (!text || !text[0]) return -1;
  if ((text[0] == 'r' || text[0] == 'R') && isdigit((unsigned char)text[1])) {
    char* end = NULL;
    long reg = strtol(text + 1, &end, 10);
    if (*end == '\0' && reg >= 0 && reg <= 31) return (int)reg;
    return -1;
  }
  if (strcmp(text, "X") == 0) return 26;
  if (strcmp(text, "Y") == 0) return 28;
  if (strcmp(text, "Z") == 0) return 30;
  uint32_t sym = find_symbol(text);
  if (sym <= 31) return (int)sym;
  return -1;
}

static int32_t parse_signed_atom(
    AsmToken* args, int* idx, int num_args, bool* resolved
) {
  int32_t sign = 1;
  if (*idx < num_args && args[*idx].type == ASM_TOK_MINUS) {
    sign = -1;
    (*idx)++;
  } else if (*idx < num_args && args[*idx].type == ASM_TOK_PLUS) {
    (*idx)++;
  }
  if (*idx < num_args && args[*idx].type == ASM_TOK_NUMBER) {
    *resolved = true;
    return sign * args[(*idx)++].value;
  }
  if (*idx < num_args && args[*idx].type == ASM_TOK_IDENTIFIER) {
    uint32_t sym = find_symbol(args[(*idx)++].text);
    if (sym != 0xFFFFFFFF) {
      *resolved = true;
      return sign * (int32_t)sym;
    }
  }
  *resolved = false;
  return 0;
}

static int32_t parse_expr(AsmToken* args, int* idx, int num_args, bool* ok) {
  *ok = false;
  if (*idx < num_args && args[*idx].type == ASM_TOK_IDENTIFIER) {
    if (strcmp(args[*idx].text, "lo8") == 0 ||
        strcmp(args[*idx].text, "hi8") == 0) {
      bool lo = (args[*idx].text[0] == 'l');
      (*idx)++;  // lo8/hi8
      if (*idx >= num_args || args[*idx].type != ASM_TOK_LPAREN) return 0;
      (*idx)++;  // (
      bool resolved = false;
      int32_t val = parse_signed_atom(args, idx, num_args, &resolved);
      if (*idx < num_args && args[*idx].type == ASM_TOK_RPAREN) (*idx)++;
      if (!resolved) return 0;
      *ok = true;
      return lo ? (val & 0xFF) : (((uint32_t)val >> 8) & 0xFF);
    }
  }
  return parse_signed_atom(args, idx, num_args, ok);
}

void dasm_cleanup(void) {
  while (symbols) {
    Symbol* s = symbols;
    symbols = s->next;
    free(s);
  }
  while (fixups) {
    Fixup* f = fixups;
    fixups = f->next;
    free(f);
  }
}

void dasm_init(void) {
  dasm_pc = 0;
  dasm_base = 0;
  active_page_offset = 0;
  active_page_buf = NULL;
  dasm_oom = false;
  dasm_local_err = false;
  dasm_cleanup();
}

void dasm_set_base(uint32_t base_byte_addr) { dasm_base = base_byte_addr; }

void dasm_set_active_page(uint32_t page_byte_offset, uint8_t* page_buf) {
  active_page_offset = page_byte_offset & ~(uint32_t)511;
  active_page_buf = page_buf;
}

typedef struct {
  const char* name;
  uint16_t opcode;
} OpEntry;

static const OpEntry implied_ops[] = {
    {"nop", 0x0000},   {"ret", 0x9508}, {"icall", 0x9509}, {"ijmp", 0x9409},
    {"reti", 0x9518},  {"sei", 0x9478}, {"cli", 0x94F8},   {"sleep", 0x9588},
    {"break", 0x9598}, {"wdr", 0x95A8},
};

static const OpEntry two_reg_ops[] = {
    {"cpc", 0x0400}, {"sbc", 0x0800}, {"add", 0x0C00}, {"cpse", 0x1000},
    {"cp", 0x1400},  {"sub", 0x1800}, {"adc", 0x1C00}, {"and", 0x2000},
    {"eor", 0x2400}, {"or", 0x2800},  {"mov", 0x2C00}, {"mul", 0x9C00},
};

static const OpEntry self_reg_ops[] = {
    {"lsl", 0x0C00},
    {"rol", 0x1C00},
    {"tst", 0x2000},
    {"clr", 0x2400},
};

static const OpEntry one_reg_ops[] = {
    {"com", 0x9400}, {"neg", 0x9401},  {"swap", 0x9402}, {"inc", 0x9403},
    {"asr", 0x9405}, {"lsr", 0x9406},  {"ror", 0x9407},  {"dec", 0x940A},
    {"pop", 0x900F}, {"push", 0x920F},
};

static const OpEntry imm_reg_ops[] = {
    {"cpi", 0x3000}, {"sbci", 0x4000}, {"subi", 0x5000},
    {"ori", 0x6000}, {"sbr", 0x6000},  {"andi", 0x7000},
};

static const OpEntry branch_ops[] = {
    {"brlo", 0xF000}, {"brcs", 0xF000}, {"breq", 0xF001}, {"brmi", 0xF002},
    {"brlt", 0xF004}, {"brsh", 0xF400}, {"brcc", 0xF400}, {"brne", 0xF401},
    {"brpl", 0xF402}, {"brge", 0xF404},
};

static bool find_op(
    const OpEntry* table, size_t count, const char* name, uint16_t* out_op
) {
  for (size_t i = 0; i < count; i++) {
    if (strcmp(table[i].name, name) == 0) {
      *out_op = table[i].opcode;
      return true;
    }
  }
  return false;
}

static bool parse_rel_dot(
    AsmToken* args, int num_args, int32_t* out_k, const char* mnemonic
) {
  if (num_args < 1 || strcmp(args[0].text, ".") != 0) return false;
  int32_t byte_off = 0;
  if (num_args >= 3 &&
      (args[1].type == ASM_TOK_PLUS || args[1].type == ASM_TOK_MINUS) &&
      args[2].type == ASM_TOK_NUMBER) {
    byte_off = (args[1].type == ASM_TOK_MINUS) ? -args[2].value : args[2].value;
  } else if (num_args != 1) {
    fprintf(
        stderr, "Assembler error: invalid relative offset in '%s'\n", mnemonic
    );
    *out_k = INT32_MAX;
    return true;
  }
  if (byte_off % 2 != 0) {
    fprintf(
        stderr, "Assembler error: odd byte offset %ld in '%s'\n", (long)byte_off,
        mnemonic
    );
    *out_k = INT32_MAX;
    return true;
  }
  *out_k = byte_off / 2;
  return true;
}

static int parse_ptr_mode(AsmToken* args, int start, int end, uint16_t* mode) {
  int count = end - start;
  if (count == 1) {
    if (strcmp(args[start].text, "Z") == 0) {
      *mode = 0x8000;
      return 0;
    }
    if (strcmp(args[start].text, "Y") == 0) {
      *mode = 0x8008;
      return 0;
    }
    if (strcmp(args[start].text, "X") == 0) {
      *mode = 0x900C;
      return 0;
    }
  } else if (count == 2 && args[start + 1].type == ASM_TOK_PLUS) {
    if (strcmp(args[start].text, "Z") == 0) {
      *mode = 0x9001;
      return 0;
    }
    if (strcmp(args[start].text, "Y") == 0) {
      *mode = 0x9009;
      return 0;
    }
    if (strcmp(args[start].text, "X") == 0) {
      *mode = 0x900D;
      return 0;
    }
  } else if (count == 2 && args[start].type == ASM_TOK_MINUS) {
    if (strcmp(args[start + 1].text, "Z") == 0) {
      *mode = 0x9002;
      return 0;
    }
    if (strcmp(args[start + 1].text, "Y") == 0) {
      *mode = 0x900A;
      return 0;
    }
    if (strcmp(args[start + 1].text, "X") == 0) {
      *mode = 0x900E;
      return 0;
    }
  }
  return -1;
}

#define MAX_ASM_ARGS 16

static int dasm_emit_line(const char* asm_line, uint32_t* out_inst) {
  const char* s = asm_line;
  AsmToken t;
  while ((t = next_asm_token(&s)).type != ASM_TOK_EOF) {
    if (t.type == ASM_TOK_NEWLINE) {
      continue;
    }

    if (t.type == ASM_TOK_LABEL) {
      dasm_add_symbol(t.text, dasm_pc);
      if (is_local_label(t.text)) {
        resolve_local_label_fixups(t.text, dasm_pc);
      }
      continue;
    }

    if (t.type == ASM_TOK_DIRECTIVE) {
      if (strcmp(t.text, ".global") == 0) {
        dasm_flush_locals();
      }
      while (*s != '\n' && *s != '\0') s++;
      continue;
    }

    if (t.type == ASM_TOK_IDENTIFIER) {
      const char* temp = s;
      while (*temp && isspace((unsigned char)*temp) && *temp != '\n') temp++;
      if (*temp == '=') {
        s = temp + 1;
        AsmToken val_tok = next_asm_token(&s);
        if (val_tok.type == ASM_TOK_NUMBER) {
          dasm_add_symbol(t.text, val_tok.value);
        } else {
          fprintf(
              stderr, "Assembler error: expected number in assignment '%s'\n",
              t.text
          );
          return -1;
        }
        while (*s != '\n' && *s != '\0') s++;
        continue;
      }

      char mnemonic[32];
      strcpy(mnemonic, t.text);
      AsmToken args[MAX_ASM_ARGS] = {0};
      int num_args = 0;
      while ((t = next_asm_token(&s)).type != ASM_TOK_NEWLINE &&
             t.type != ASM_TOK_EOF) {
        if (t.type != ASM_TOK_COMMA) {
          if (num_args >= MAX_ASM_ARGS) {
            fprintf(
                stderr, "Assembler error: too many tokens for '%s'\n", mnemonic
            );
            return -1;
          }
          args[num_args++] = t;
        }
      }

      uint32_t inst32 = 0;
      uint16_t op = 0;
      int emitted_bytes = 2;
      bool encoded = false;
      uint16_t base_op = 0;

      if (find_op(
              implied_ops, sizeof(implied_ops) / sizeof(implied_ops[0]),
              mnemonic, &base_op
          )) {
        if (num_args != 0) {
          fprintf(
              stderr, "Assembler error: '%s' takes no operands\n", mnemonic
          );
          return -1;
        }
        op = base_op;
        encoded = true;
      } else if (
          find_op(
              two_reg_ops, sizeof(two_reg_ops) / sizeof(two_reg_ops[0]),
              mnemonic, &base_op
          )
      ) {
        int d = (num_args >= 2) ? get_reg(args[0].text) : -1;
        int r = (num_args >= 2) ? get_reg(args[1].text) : -1;
        if (num_args != 2 || d < 0 || d > 31 || r < 0 || r > 31) {
          fprintf(
              stderr, "Assembler error: invalid registers for '%s'\n", mnemonic
          );
          return -1;
        }
        op = base_op | ((r & 0x10) << 5) | ((d & 0x1F) << 4) | (r & 0x0F);
        encoded = true;
      } else if (
          find_op(
              self_reg_ops, sizeof(self_reg_ops) / sizeof(self_reg_ops[0]),
              mnemonic, &base_op
          )
      ) {
        int d = (num_args == 1) ? get_reg(args[0].text) : -1;
        if (d < 0 || d > 31) {
          fprintf(
              stderr, "Assembler error: invalid register for '%s'\n", mnemonic
          );
          return -1;
        }
        op = base_op | ((d & 0x10) << 5) | ((d & 0x1F) << 4) | (d & 0x0F);
        encoded = true;
      } else if (
          find_op(
              one_reg_ops, sizeof(one_reg_ops) / sizeof(one_reg_ops[0]),
              mnemonic, &base_op
          )
      ) {
        int d = (num_args == 1) ? get_reg(args[0].text) : -1;
        if (d < 0 || d > 31) {
          fprintf(
              stderr, "Assembler error: invalid register for '%s'\n", mnemonic
          );
          return -1;
        }
        op = base_op | ((d & 0x1F) << 4);
        encoded = true;
      } else if (strcmp(mnemonic, "ldi") == 0) {
        int d = (num_args >= 2) ? get_reg(args[0].text) : -1;
        if (d < 16 || d > 31) {
          fprintf(stderr, "Assembler error: 'ldi' requires r16..r31\n");
          return -1;
        }
        int arg_idx = 1;
        int32_t k = 0;
        if (args[1].type == ASM_TOK_IDENTIFIER) {
          if (strcmp(args[1].text, "lo8") == 0 ||
              strcmp(args[1].text, "hi8") == 0) {
            bool lo = (args[1].text[0] == 'l');
            int fixup_type = lo ? 2 : 3;
            if (num_args < 5 || args[2].type != ASM_TOK_LPAREN) {
              fprintf(stderr, "Assembler error: malformed lo8/hi8 in 'ldi'\n");
              return -1;
            }
            if (args[3].type == ASM_TOK_IDENTIFIER &&
                strcmp(args[3].text, "pm") == 0) {
              if (num_args < 6 || !args[5].text[0]) {
                fprintf(stderr, "Assembler error: malformed pm() in 'ldi'\n");
                return -1;
              }
              fixup_type = lo ? 4 : 5;
              const char* target = args[5].text;
              uint32_t val = find_symbol(target);
              if (val == 0xFFFFFFFF) {
                add_fixup(target, dasm_pc, fixup_type);
              } else {
                int32_t rel = (int32_t)(val - (dasm_pc - (lo ? 4U : 6U))) / 2;
                k = lo ? (rel & 0xFF) : (((uint32_t)rel >> 8) & 0xFF);
              }
            } else {
              bool ok = false;
              k = parse_expr(args, &arg_idx, num_args, &ok);
              if (!ok) {
                if (args[3].type == ASM_TOK_IDENTIFIER) {
                  add_fixup(args[3].text, dasm_pc, fixup_type);
                } else {
                  fprintf(
                      stderr, "Assembler error: invalid operand in 'ldi'\n"
                  );
                  return -1;
                }
              }
            }
          } else {
            uint32_t val = find_symbol(args[1].text);
            if (val == 0xFFFFFFFF) {
              add_fixup(args[1].text, dasm_pc, 2);
            } else {
              k = val & 0xFF;
            }
          }
        } else {
          bool ok = false;
          k = parse_expr(args, &arg_idx, num_args, &ok);
          if (!ok || k < -128 || k > 255) {
            fprintf(stderr, "Assembler error: invalid immediate for 'ldi'\n");
            return -1;
          }
        }

        op = 0xE000 | ((k & 0xF0) << 4) | ((d & 0x0F) << 4) | (k & 0x0F);
        encoded = true;
      } else if (
          find_op(
              imm_reg_ops, sizeof(imm_reg_ops) / sizeof(imm_reg_ops[0]),
              mnemonic, &base_op
          )
      ) {
        int d = (num_args >= 2) ? get_reg(args[0].text) : -1;
        if (d < 16 || d > 31) {
          fprintf(
              stderr, "Assembler error: '%s' requires r16..r31\n", mnemonic
          );
          return -1;
        }
        int arg_idx = 1;
        bool ok = false;
        int32_t k = parse_expr(args, &arg_idx, num_args, &ok);
        if (!ok || k < -128 || k > 255) {
          fprintf(
              stderr, "Assembler error: invalid immediate for '%s'\n", mnemonic
          );
          return -1;
        }
        op = base_op | ((k & 0xF0) << 4) | ((d & 0x0F) << 4) | (k & 0x0F);
        encoded = true;
      } else if (
          strcmp(mnemonic, "rcall") == 0 || strcmp(mnemonic, "rjmp") == 0
      ) {
        if (num_args < 1) {
          fprintf(
              stderr, "Assembler error: missing target for '%s'\n", mnemonic
          );
          return -1;
        }
        int32_t k = 0;
        if (parse_rel_dot(args, num_args, &k, mnemonic)) {
          if (k == INT32_MAX) return -1;
        } else {
          if (!args[0].text[0]) {
            fprintf(
                stderr, "Assembler error: invalid target for '%s'\n", mnemonic
            );
            return -1;
          }
          uint32_t target = find_symbol(args[0].text);
          if (target == 0xFFFFFFFF) {
            add_fixup(args[0].text, dasm_pc, 0);
          } else {
            k = (int32_t)(target - (dasm_pc + 2)) / 2;
          }
        }
        if (k < -2048 || k > 2047) {
          fprintf(
              stderr, "Assembler error: '%s' offset %ld out of range\n",
              mnemonic, (long)k
          );
          return -1;
        }
        op = (strcmp(mnemonic, "rcall") == 0 ? 0xD000 : 0xC000) |
             ((uint16_t)k & 0x0FFF);
        encoded = true;
      } else if (
          strcmp(mnemonic, "call") == 0 || strcmp(mnemonic, "jmp") == 0
      ) {
        if (num_args != 1) {
          fprintf(
              stderr, "Assembler error: invalid target for '%s'\n", mnemonic
          );
          return -1;
        }
        uint16_t base = (strcmp(mnemonic, "call") == 0) ? 0x940E : 0x940C;
        uint32_t k = 0;
        bool resolved = false;
        uint32_t abs_byte = 0;

        if (args[0].type == ASM_TOK_NUMBER) {
          if (args[0].value < 0) {
            fprintf(
                stderr, "Assembler error: negative target for '%s'\n", mnemonic
            );
            return -1;
          }
          abs_byte = (uint32_t)args[0].value;
          resolved = true;
        } else if (strcmp(args[0].text, ".") == 0) {
          abs_byte = dasm_base + dasm_pc;
          resolved = true;
        } else if (args[0].text[0]) {
          uint32_t target = find_symbol(args[0].text);
          if (target == 0xFFFFFFFF) {
            add_fixup(args[0].text, dasm_pc, 6);
          } else {
            abs_byte = dasm_base + target;
            resolved = true;
          }
        } else {
          fprintf(
              stderr, "Assembler error: invalid target for '%s'\n", mnemonic
          );
          return -1;
        }

        if (resolved) {
          if ((abs_byte & 1U) != 0 || abs_byte >= (1UL << 23)) {
            fprintf(
                stderr,
                "Assembler error: '%s' target 0x%lX out of range\n",
                mnemonic, (unsigned long)abs_byte
            );
            return -1;
          }
          k = abs_byte >> 1;
        }
        op = base | (uint16_t)((((k >> 17) & 0x1FU) << 4) | ((k >> 16) & 0x01U));
        inst32 = ((k & 0xFFFFU) << 16) | op;
        emitted_bytes = 4;
        encoded = true;
      } else if (
          find_op(
              branch_ops, sizeof(branch_ops) / sizeof(branch_ops[0]), mnemonic,
              &base_op
          )
      ) {
        if (num_args < 1) {
          fprintf(
              stderr, "Assembler error: missing target for '%s'\n", mnemonic
          );
          return -1;
        }
        int32_t k = 0;
        if (parse_rel_dot(args, num_args, &k, mnemonic)) {
          if (k == INT32_MAX) return -1;
        } else {
          if (!args[0].text[0]) {
            fprintf(
                stderr, "Assembler error: invalid target for '%s'\n", mnemonic
            );
            return -1;
          }
          uint32_t target = find_symbol(args[0].text);
          if (target == 0xFFFFFFFF) {
            add_fixup(args[0].text, dasm_pc, 1);
          } else {
            k = (int32_t)(target - (dasm_pc + 2)) / 2;
          }
        }
        if (k < -64 || k > 63) {
          fprintf(
              stderr, "Assembler error: '%s' offset %ld out of range\n",
              mnemonic, (long)k
          );
          return -1;
        }
        op = base_op | (((uint16_t)k & 0x7F) << 3);
        encoded = true;
      } else if (strcmp(mnemonic, "out") == 0) {
        int arg_idx = 0;
        bool ok = false;
        int32_t A = parse_expr(args, &arg_idx, num_args, &ok);
        int r = (arg_idx < num_args) ? get_reg(args[arg_idx].text) : -1;
        if (!ok || A < 0 || A > 63 || r < 0 || r > 31) {
          fprintf(stderr, "Assembler error: invalid operands for 'out'\n");
          return -1;
        }
        op = 0xB800 | ((r & 0x1F) << 4) | ((A & 0x30) << 5) | (A & 0x0F);
        encoded = true;
      } else if (strcmp(mnemonic, "in") == 0) {
        int r = (num_args >= 2) ? get_reg(args[0].text) : -1;
        int arg_idx = 1;
        bool ok = false;
        int32_t A = parse_expr(args, &arg_idx, num_args, &ok);
        if (!ok || A < 0 || A > 63 || r < 0 || r > 31) {
          fprintf(stderr, "Assembler error: invalid operands for 'in'\n");
          return -1;
        }
        op = 0xB000 | ((r & 0x1F) << 4) | ((A & 0x30) << 5) | (A & 0x0F);
        encoded = true;
      } else if (strcmp(mnemonic, "sbi") == 0 || strcmp(mnemonic, "cbi") == 0) {
        int arg_idx = 0;
        bool ok_a = false, ok_b = false;
        int32_t A = parse_expr(args, &arg_idx, num_args, &ok_a);
        int32_t b = parse_expr(args, &arg_idx, num_args, &ok_b);
        if (!ok_a || !ok_b || A < 0 || A > 31 || b < 0 || b > 7) {
          fprintf(
              stderr, "Assembler error: invalid operands for '%s'\n", mnemonic
          );
          return -1;
        }
        op = (strcmp(mnemonic, "sbi") == 0 ? 0x9A00 : 0x9800) |
             ((A & 0x1F) << 3) | (b & 0x07);
        encoded = true;
      } else if (strcmp(mnemonic, "st") == 0) {
        int r = (num_args >= 2) ? get_reg(args[num_args - 1].text) : -1;
        uint16_t mode = 0;
        if (r < 0 || r > 31 ||
            parse_ptr_mode(args, 0, num_args - 1, &mode) != 0) {
          fprintf(stderr, "Assembler error: invalid operands for 'st'\n");
          return -1;
        }
        op = mode | 0x0200 | ((r & 0x1F) << 4);
        encoded = true;
      } else if (strcmp(mnemonic, "ld") == 0) {
        int d = (num_args >= 2) ? get_reg(args[0].text) : -1;
        uint16_t mode = 0;
        if (d < 0 || d > 31 || parse_ptr_mode(args, 1, num_args, &mode) != 0) {
          fprintf(stderr, "Assembler error: invalid operands for 'ld'\n");
          return -1;
        }
        op = mode | ((d & 0x1F) << 4);
        encoded = true;
      } else if (strcmp(mnemonic, "std") == 0) {
        if (num_args < 2) {
          fprintf(stderr, "Assembler error: missing operands for 'std'\n");
          return -1;
        }
        bool is_y = (strcmp(args[0].text, "Y") == 0);
        bool is_z = (strcmp(args[0].text, "Z") == 0);
        int32_t q = 0;
        if (num_args == 4 && args[1].type == ASM_TOK_PLUS &&
            args[2].type == ASM_TOK_NUMBER) {
          q = args[2].value;
        } else if (num_args != 2) {
          fprintf(stderr, "Assembler error: invalid displacement in 'std'\n");
          return -1;
        }
        int r = get_reg(args[num_args - 1].text);
        if ((!is_y && !is_z) || q < 0 || q > 63 || r < 0 || r > 31) {
          fprintf(stderr, "Assembler error: invalid operands for 'std'\n");
          return -1;
        }
        uint16_t yz_bit = is_y ? 0x0008 : 0x0000;
        op = 0x8200 | yz_bit | ((r & 0x1F) << 4) | ((q & 0x20) << 8) |
             ((q & 0x18) << 7) | (q & 0x07);
        encoded = true;
      } else if (strcmp(mnemonic, "ldd") == 0) {
        if (num_args < 2) {
          fprintf(stderr, "Assembler error: missing operands for 'ldd'\n");
          return -1;
        }
        int d = get_reg(args[0].text);
        bool is_y = (strcmp(args[1].text, "Y") == 0);
        bool is_z = (strcmp(args[1].text, "Z") == 0);
        int32_t q = 0;
        if (num_args == 4 && args[2].type == ASM_TOK_PLUS &&
            args[3].type == ASM_TOK_NUMBER) {
          q = args[3].value;
        } else if (num_args != 2) {
          fprintf(stderr, "Assembler error: invalid displacement in 'ldd'\n");
          return -1;
        }
        if ((!is_y && !is_z) || q < 0 || q > 63 || d < 0 || d > 31) {
          fprintf(stderr, "Assembler error: invalid operands for 'ldd'\n");
          return -1;
        }
        uint16_t yz_bit = is_y ? 0x0008 : 0x0000;
        op = 0x8000 | yz_bit | ((d & 0x1F) << 4) | ((q & 0x20) << 8) |
             ((q & 0x18) << 7) | (q & 0x07);
        encoded = true;
      } else if (strcmp(mnemonic, "lds") == 0) {
        int d = (num_args >= 2) ? get_reg(args[0].text) : -1;
        int arg_idx = 1;
        bool ok = false;
        int32_t addr = parse_expr(args, &arg_idx, num_args, &ok);
        if (d < 0 || d > 31 || !ok || addr < 0 || addr > 0xFFFFL) {
          fprintf(stderr, "Assembler error: invalid operands for 'lds'\n");
          return -1;
        }
        op = 0x9000 | ((d & 0x1F) << 4);
        inst32 = ((uint32_t)(addr & 0xFFFF) << 16) | op;
        emitted_bytes = 4;
        encoded = true;
      } else if (strcmp(mnemonic, "sts") == 0) {
        int arg_idx = 0;
        bool ok = false;
        int32_t addr = parse_expr(args, &arg_idx, num_args, &ok);
        int r = (arg_idx < num_args) ? get_reg(args[arg_idx].text) : -1;
        if (r < 0 || r > 31 || !ok || addr < 0 || addr > 0xFFFFL) {
          fprintf(stderr, "Assembler error: invalid operands for 'sts'\n");
          return -1;
        }
        op = 0x9200 | ((r & 0x1F) << 4);
        inst32 = ((uint32_t)(addr & 0xFFFF) << 16) | op;
        emitted_bytes = 4;
        encoded = true;
      } else if (
          strcmp(mnemonic, "adiw") == 0 || strcmp(mnemonic, "sbiw") == 0
      ) {
        int r = (num_args == 2) ? get_reg(args[0].text) : -1;
        int arg_idx = 1;
        bool ok = false;
        int32_t k = parse_expr(args, &arg_idx, num_args, &ok);
        if ((r != 24 && r != 26 && r != 28 && r != 30) || !ok || k < 0 ||
            k > 63) {
          fprintf(
              stderr, "Assembler error: invalid operands for '%s'\n", mnemonic
          );
          return -1;
        }
        int d = (r - 24) / 2;
        op = (strcmp(mnemonic, "adiw") == 0 ? 0x9600 : 0x9700) |
             ((k & 0x30) << 2) | (d << 4) | (k & 0x0F);
        encoded = true;
      } else if (strcmp(mnemonic, "movw") == 0) {
        int d = (num_args == 2) ? get_reg(args[0].text) : -1;
        int r = (num_args == 2) ? get_reg(args[1].text) : -1;
        if (d < 0 || d > 30 || (d % 2) != 0 || r < 0 || r > 30 ||
            (r % 2) != 0) {
          fprintf(stderr, "Assembler error: invalid registers for 'movw'\n");
          return -1;
        }
        op = 0x0100 | ((d / 2) << 4) | (r / 2);
        encoded = true;
      }

      if (!encoded) {
        fprintf(
            stderr, "Assembler error: unknown instruction '%s'\n", mnemonic
        );
        return -1;
      }

      if (emitted_bytes == 2) inst32 = op;
      if (out_inst) *out_inst = inst32;
      dasm_pc += emitted_bytes;
      return emitted_bytes;
    }
  }
  return 0;
}

int dasm_emit(const char* asm_line, uint32_t* out_inst) {
  int len = dasm_emit_line(asm_line, out_inst);
  if (dasm_oom) {
    fprintf(stderr, "Assembler error: out of memory\n");
    return -1;
  }
  if (dasm_local_err) {
    dasm_local_err = false;
    return -1;
  }
  return len;
}
