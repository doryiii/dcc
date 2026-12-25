#ifndef DASM_H
#define DASM_H

#include <stdint.h>
#include <stdio.h>

typedef void (*dasm_read_page_fn)(uint32_t page_addr, uint8_t* page_buf);
typedef void (*dasm_write_page_fn)(uint32_t page_addr, uint8_t* page_buf);

void dasm_init(void);
void dasm_set_base(uint32_t base_byte_addr);
void dasm_set_active_page(uint32_t page_byte_offset, uint8_t* page_buf);
void dasm_flush_locals(void);
void dasm_cleanup(void);
void dasm_add_symbol(const char* name, uint32_t address);
int dasm_emit(const char* asm_line, uint32_t* out_inst);
int dasm_apply_fixups(
    dasm_read_page_fn read_page, dasm_write_page_fn write_page
);

#endif
