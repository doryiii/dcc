#include "preprocessor.h"

#include <ctype.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "error.h"

typedef struct Macro {
  char* name;
  char* value;
  char** args;
  int num_args;
  bool is_func;
  struct Macro* next;
} Macro;

typedef enum {
  PP_NORMAL = 0,
  PP_LINE_COMMENT,
  PP_BLOCK_COMMENT,
  PP_STRING,
  PP_CHAR,
} PpState;

static Macro* macros = NULL;
static int (*underlying_getchar)(void) = NULL;
static int raw_pushback = -1;

static char* pending_buf = NULL;
static int pending_cap = 0;
static int pending_pos = 0;
static int pending_len = 0;

static PpState pp_state = PP_NORMAL;
static bool pp_escape = false;
static bool pp_block_star = false;
static bool at_line_start = true;

// Heap buffers live in statics so preprocessor_cleanup() can free them if a
// compiler_error() longjmps out mid-directive or mid-expansion.
static char* dir_line = NULL;
static char** call_args = NULL;
static int num_call_args = 0;

__attribute__((noreturn)) static void pp_oom(void) {
  compiler_error("Error: Out of memory\n");
}

static void free_call_args(void) {
  for (int j = 0; j < num_call_args; j++) free(call_args[j]);
  free(call_args);
  call_args = NULL;
  num_call_args = 0;
}

#define INITIAL_PENDING_CAP 256

static int raw_getc(void) {
  if (raw_pushback != -1) {
    int c = raw_pushback;
    raw_pushback = -1;
    return c;
  }
  return underlying_getchar ? underlying_getchar() : EOF;
}

static void raw_ungetc(int c) {
  if (c != EOF) raw_pushback = c;
}

// Takes ownership of name and args (freed here on allocation failure).
static void add_macro(
    char* name, const char* value, char** args, int num_args, bool is_func
) {
  Macro* m = (Macro*)malloc(sizeof(Macro));
  char* v = strdup(value);
  if (!m || !v) {
    free(m);
    free(v);
    free(name);
    for (int i = 0; i < num_args; i++) free(args[i]);
    free(args);
    pp_oom();
  }
  m->name = name;
  m->value = v;
  m->args = args;
  m->num_args = num_args;
  m->is_func = is_func;
  m->next = macros;
  macros = m;
}

void preprocessor_cleanup(void) {
  Macro* m = macros;
  while (m) {
    Macro* next = m->next;
    free(m->name);
    free(m->value);
    for (int i = 0; i < m->num_args; i++) {
      free(m->args[i]);
    }
    free(m->args);
    free(m);
    m = next;
  }
  macros = NULL;

  free(dir_line);
  dir_line = NULL;
  free_call_args();
  free(pending_buf);
  pending_buf = NULL;
  pending_cap = 0;
  pending_pos = 0;
  pending_len = 0;
}

static Macro* find_macro(const char* name, int length) {
  Macro* m = macros;
  while (m) {
    if (strlen(m->name) == (size_t)length &&
        strncmp(m->name, name, length) == 0)
      return m;
    m = m->next;
  }
  return NULL;
}

void preprocessor_init(int (*getchar_cb)(void)) {
  underlying_getchar = getchar_cb;
  raw_pushback = -1;
  if (!pending_buf) {
    pending_cap = INITIAL_PENDING_CAP;
    pending_buf = (char*)malloc(pending_cap);
    if (!pending_buf) pp_oom();
  }
  pending_pos = 0;
  pending_len = 0;
  pp_state = PP_NORMAL;
  pp_escape = false;
  pp_block_star = false;
  at_line_start = true;
}

static void append_n_to_pending(const char* s, int len) {
  if (!pending_buf || len <= 0) return;
  if (pending_len + len + 1 > pending_cap) {
    int need = pending_len + len + 1;
    int new_cap = pending_cap ? pending_cap : INITIAL_PENDING_CAP;
    // Doubling past 16384 would overflow a 16-bit AVR int (and loop forever).
    while (new_cap < need) new_cap = (new_cap > 16384) ? need : new_cap * 2;
    char* grown = (char*)realloc(pending_buf, new_cap);
    if (!grown) pp_oom();
    pending_buf = grown;
    pending_cap = new_cap;
  }
  memcpy(pending_buf + pending_len, s, len);
  pending_len += len;
  pending_buf[pending_len] = '\0';
}

static void append_char_to_pending(char c) { append_n_to_pending(&c, 1); }

static void append_to_pending(const char* s) {
  append_n_to_pending(s, (int)strlen(s));
}

// Copies a quoted literal ('...' or "...") from *s to pending_buf verbatim so
// identifiers inside literals are never macro-expanded.
static const char* copy_quoted_to_pending(const char* s) {
  char quote = *s++;
  append_char_to_pending(quote);
  while (*s) {
    char c = *s++;
    append_char_to_pending(c);
    if (c == '\\' && *s) {
      append_char_to_pending(*s++);
    } else if (c == quote) {
      break;
    }
  }
  return s;
}

static void append_expanded(const char* s, int depth) {
  if (depth > 8) {
    append_to_pending(s);
    return;
  }
  while (*s) {
    if (*s == '"' || *s == '\'') {
      s = copy_quoted_to_pending(s);
    } else if (isalpha((unsigned char)*s) || *s == '_') {
      const char* start = s;
      while (isalnum((unsigned char)*s) || *s == '_') s++;
      int len = (int)(s - start);
      Macro* sub = find_macro(start, len);
      if (sub && !sub->is_func) {
        append_expanded(sub->value, depth + 1);
      } else {
        append_n_to_pending(start, len);
      }
    } else {
      append_char_to_pending(*s++);
    }
  }
}

// Reads a preprocessor directive line (after leading '#'), stripping // and
// /* */ comments while preserving quoted literals and counting newlines.
static void handle_directive(void) {
  int cap = 128;
  int len = 0;
  int extra_newlines = 0;
  char* line = dir_line = (char*)malloc(cap);
  if (!line) pp_oom();

  char quote = '\0';
  bool esc = false;
  int c;
  while ((c = raw_getc()) != EOF) {
    if (quote) {
      if (c == '\n') {
        extra_newlines++;
        break;
      }
      if (len + 2 >= cap) {
        cap *= 2;
        char* grown = (char*)realloc(line, cap);
        if (!grown) pp_oom();
        line = dir_line = grown;
      }
      line[len++] = (char)c;
      if (esc) {
        esc = false;
      } else if (c == '\\') {
        esc = true;
      } else if (c == quote) {
        quote = '\0';
      }
      continue;
    }

    if (c == '\n') {
      extra_newlines++;
      break;
    }
    if (c == '"' || c == '\'') {
      quote = (char)c;
      if (len + 2 >= cap) {
        cap *= 2;
        char* grown = (char*)realloc(line, cap);
        if (!grown) pp_oom();
        line = dir_line = grown;
      }
      line[len++] = (char)c;
      continue;
    }
    if (c == '/') {
      int next = raw_getc();
      if (next == '/') {
        while ((c = raw_getc()) != '\n' && c != EOF);
        if (c == '\n') extra_newlines++;
        break;
      } else if (next == '*') {
        // Replace block comment with a single space and consume until */
        if (len + 2 >= cap) {
          cap *= 2;
          char* grown = (char*)realloc(line, cap);
          if (!grown) pp_oom();
          line = dir_line = grown;
        }
        line[len++] = ' ';
        int prev = 0;
        while ((c = raw_getc()) != EOF) {
          if (c == '\n') extra_newlines++;
          if (prev == '*' && c == '/') break;
          prev = c;
        }
        continue;
      } else {
        raw_ungetc(next);
      }
    }

    if (len + 2 >= cap) {
      cap *= 2;
      char* grown = (char*)realloc(line, cap);
      if (!grown) pp_oom();
      line = dir_line = grown;
    }
    line[len++] = (char)c;
  }
  line[len] = '\0';

  char* s = line;
  while (isspace((unsigned char)*s)) s++;
  if (strncmp(s, "define", 6) == 0 &&
      (s[6] == '\0' || isspace((unsigned char)s[6]))) {
    s += 6;
    while (isspace((unsigned char)*s)) s++;
    char* name_start = s;
    while (isalnum((unsigned char)*s) || *s == '_') s++;
    int name_len = (int)(s - name_start);
    if (name_len > 0) {
      char* name = strndup(name_start, name_len);
      if (!name) pp_oom();
      char** args = NULL;
      int num_args = 0;
      bool is_func = false;
      if (*s == '(') {
        is_func = true;
        s++;
        while (*s != ')' && *s != '\0') {
          while (isspace((unsigned char)*s) || *s == ',') s++;
          char* arg_start = s;
          while (isalnum((unsigned char)*s) || *s == '_') s++;
          int arg_len = (int)(s - arg_start);
          if (arg_len > 0) {
            char** grown =
                (char**)realloc(args, sizeof(char*) * (num_args + 1));
            char* arg = grown ? strndup(arg_start, arg_len) : NULL;
            if (grown) args = grown;
            if (!arg) {
              for (int j = 0; j < num_args; j++) free(args[j]);
              free(args);
              free(name);
              pp_oom();
            }
            args[num_args++] = arg;
          }
          while (isspace((unsigned char)*s)) s++;
        }
        if (*s == ')') s++;
      }

      while (isspace((unsigned char)*s)) s++;
      int vlen = (int)strlen(s);
      while (vlen > 0 && isspace((unsigned char)s[vlen - 1])) {
        s[--vlen] = '\0';
      }
      add_macro(name, s, args, num_args, is_func);
    }
  }

  free(line);
  dir_line = NULL;
  for (int n = 0; n < extra_newlines; n++) {
    append_char_to_pending('\n');
  }
  at_line_start = true;
}

int preprocessor_getchar(void) {
  while (1) {
    if (pending_pos < pending_len) {
      return (unsigned char)pending_buf[pending_pos++];
    }

    pending_pos = 0;
    pending_len = 0;

    int c = raw_getc();
    if (c == EOF) return EOF;

    // Pass comments and string/character literals straight through without
    // triggering '#' directives or macro expansion inside them.
    if (pp_state == PP_LINE_COMMENT) {
      if (c == '\n') {
        pp_state = PP_NORMAL;
        at_line_start = true;
      }
      return c;
    }
    if (pp_state == PP_BLOCK_COMMENT) {
      if (pp_block_star && c == '/') {
        pp_state = PP_NORMAL;
        pp_block_star = false;
      } else {
        pp_block_star = (c == '*');
      }
      if (c == '\n') at_line_start = true;
      return c;
    }
    if (pp_state == PP_STRING || pp_state == PP_CHAR) {
      char quote = (pp_state == PP_STRING) ? '"' : '\'';
      if (c == '\n') {
        pp_state = PP_NORMAL;
        pp_escape = false;
        at_line_start = true;
      } else if (pp_escape) {
        pp_escape = false;
      } else if (c == '\\') {
        pp_escape = true;
      } else if (c == quote) {
        pp_state = PP_NORMAL;
      }
      return c;
    }

    // PP_NORMAL
    if (c == '\n') {
      at_line_start = true;
      return c;
    }
    if (c == ' ' || c == '\t' || c == '\r') {
      return c;
    }

    bool was_line_start = at_line_start;
    at_line_start = false;

    if (c == '#' && was_line_start) {
      handle_directive();
      continue;
    }
    if (c == '"') {
      pp_state = PP_STRING;
      pp_escape = false;
      return c;
    }
    if (c == '\'') {
      pp_state = PP_CHAR;
      pp_escape = false;
      return c;
    }
    if (c == '/') {
      int next = raw_getc();
      if (next == '/') {
        pp_state = PP_LINE_COMMENT;
        append_char_to_pending('/');
        return '/';
      } else if (next == '*') {
        pp_state = PP_BLOCK_COMMENT;
        pp_block_star = false;
        append_char_to_pending('*');
        return '/';
      } else {
        raw_ungetc(next);
        return '/';
      }
    }

    if (isalpha((unsigned char)c) || c == '_') {
      char id[128];
      int i = 0;
      id[i++] = (char)c;
      int next_c;

      while ((next_c = raw_getc()) != EOF &&
             (isalnum((unsigned char)next_c) || next_c == '_')) {
        if (i < 127) id[i++] = (char)next_c;
      }
      id[i] = '\0';

      Macro* m = find_macro(id, i);
      if (!m) {
        raw_ungetc(next_c);
        append_to_pending(id);
        continue;
      }

      if (!m->is_func) {
        raw_ungetc(next_c);
        append_expanded(m->value, 1);
        continue;
      }

      // Function-like macro: allow optional whitespace before '('
      char ws_buf[32];
      int ws_len = 0;
      while (next_c == ' ' || next_c == '\t') {
        if (ws_len < (int)sizeof(ws_buf)) ws_buf[ws_len++] = (char)next_c;
        next_c = raw_getc();
      }
      if (next_c != '(') {
        raw_ungetc(next_c);
        append_to_pending(id);
        append_n_to_pending(ws_buf, ws_len);
        continue;
      }

      free_call_args();
      next_c = raw_getc();
      while (next_c != ')' && next_c != EOF) {
        while (isspace((unsigned char)next_c)) {
          if (next_c == '\n') at_line_start = true;
          next_c = raw_getc();
        }
        if (next_c == ')' || next_c == EOF) break;

        char arg[128];
        int ai = 0;
        int parens = 0;
        char arg_quote = '\0';
        bool arg_esc = false;
        while (next_c != EOF) {
          if (arg_quote) {
            if (arg_esc) {
              arg_esc = false;
            } else if (next_c == '\\') {
              arg_esc = true;
            } else if (next_c == arg_quote) {
              arg_quote = '\0';
            }
          } else {
            if ((next_c == ',' || next_c == ')') && parens == 0) break;
            if (next_c == '"' || next_c == '\'') {
              arg_quote = (char)next_c;
            } else if (next_c == '(') {
              parens++;
            } else if (next_c == ')') {
              parens--;
            }
          }
          if (ai < 127) arg[ai++] = (char)next_c;
          next_c = raw_getc();
        }
        while (ai > 0 && isspace((unsigned char)arg[ai - 1])) ai--;
        arg[ai] = '\0';

        char** grown =
            (char**)realloc(call_args, sizeof(char*) * (num_call_args + 1));
        if (!grown) pp_oom();
        call_args = grown;
        call_args[num_call_args] = strdup(arg);
        if (!call_args[num_call_args]) pp_oom();
        num_call_args++;
        if (next_c == ',') {
          next_c = raw_getc();
        } else if (next_c == ')') {
          break;
        }
      }

      const char* m_val = m->value;
      while (*m_val) {
        if (*m_val == '"' || *m_val == '\'') {
          m_val = copy_quoted_to_pending(m_val);
        } else if (isalpha((unsigned char)*m_val) || *m_val == '_') {
          const char* v_word_start = m_val;
          while (isalnum((unsigned char)*m_val) || *m_val == '_') m_val++;
          int v_word_len = (int)(m_val - v_word_start);
          bool replaced = false;
          for (int j = 0; j < m->num_args; j++) {
            if (strlen(m->args[j]) == (size_t)v_word_len &&
                strncmp(m->args[j], v_word_start, v_word_len) == 0) {
              if (j < num_call_args && call_args[j]) {
                append_expanded(call_args[j], 1);
              }
              replaced = true;
              break;
            }
          }
          if (!replaced) {
            Macro* sub = find_macro(v_word_start, v_word_len);
            if (sub && !sub->is_func) {
              append_expanded(sub->value, 1);
            } else {
              append_n_to_pending(v_word_start, v_word_len);
            }
          }
        } else {
          append_char_to_pending(*m_val++);
        }
      }
      free_call_args();
      continue;
    }

    return c;
  }
}

static const char* global_src_ptr;
static int string_getchar() {
  return *global_src_ptr ? (unsigned char)*global_src_ptr++ : EOF;
}

char* preprocess(const char* source) {
  global_src_ptr = source;
  preprocessor_init(string_getchar);

  int capacity = (int)strlen(source) * 2 + 1024;
  char* result = (char*)malloc(capacity);
  if (!result) return NULL;
  int i = 0;
  int c;
  while ((c = preprocessor_getchar()) != EOF) {
    if (i + 1 >= capacity) {
      capacity *= 2;
      char* grown = (char*)realloc(result, capacity);
      if (!grown) break;
      result = grown;
    }
    result[i++] = (char)c;
  }
  result[i] = '\0';
  return result;
}
