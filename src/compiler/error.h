#ifndef COMPILER_ERROR_H
#define COMPILER_ERROR_H

#include <setjmp.h>

void compiler_set_error_buf(jmp_buf* buf);
__attribute__((noreturn, format(printf, 1, 2))) void compiler_error(
    const char* fmt, ...
);

#endif
