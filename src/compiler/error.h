#ifndef COMPILER_ERROR_H
#define COMPILER_ERROR_H

#include <setjmp.h>

void compiler_set_error_buf(jmp_buf* buf);
__attribute__((noreturn, format(printf, 1, 2))) void compiler_error(
    const char* fmt, ...
);

// Bytes of stack that must stay free between the heap top and the stack
// pointer. Must cover the deepest non-recursive call chain below a
// compiler_check_stack() call site (EMIT -> emit callback -> dasm_emit ->
// flash page write) plus interrupt frames: ~1.1 KB per -fstack-usage, of which
// dasm_emit_line() alone is ~755 bytes.
#define COMPILER_STACK_RESERVE 1536

// Raises a compiler error instead of letting the stack grow into the heap.
// Called from the recursive parser and codegen entry points. No-op on host.
void compiler_check_stack(void);

#endif
