#include "error.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

static jmp_buf* error_jmp_buf = NULL;

void compiler_set_error_buf(jmp_buf* buf) { error_jmp_buf = buf; }

void compiler_error(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);

  if (error_jmp_buf) {
    longjmp(*error_jmp_buf, 1);
  }
  exit(1);
}
