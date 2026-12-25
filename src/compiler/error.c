#include "error.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#ifdef AVR_TARGET
#include <avr/io.h>
#endif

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

void compiler_check_stack(void) {
#ifdef AVR_TARGET
  extern char __heap_start;
  extern char* __brkval;
  char* heap_top = __brkval ? __brkval : &__heap_start;
  if ((char*)SP < heap_top + COMPILER_STACK_RESERVE) {
    compiler_error("Error: Out of memory (stack would collide with heap)\n");
  }
#endif
}
