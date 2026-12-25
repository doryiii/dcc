#include <avr/cpufunc.h>
#include <avr/interrupt.h>
#include <avr/io.h>
#include <avr/pgmspace.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <util/delay.h>

#include "clkctrl.h"
#include "codegen.h"
#include "dasm.h"
#include "error.h"
#include "gpio.h"
#include "parser.h"
#include "preprocessor.h"
#include "usart.h"

#ifndef BOOTSIZE_FUSE
#define BOOTSIZE_FUSE 0xC0
#endif
#define BOOT_SIZE ((uint32_t)(BOOTSIZE_FUSE) * 512UL)
#define APP_START BOOT_SIZE
#define CONSOLE_BAUD 2400

_Static_assert(
    BOOT_SIZE > 0 && BOOT_SIZE < PROGMEM_SIZE,
    "BOOTSIZE_FUSE out of range for AVR128DB28 flash"
);

// FUSES = {
//     .OSCCFG = CLKSEL_OSCHF_gc,
//     .SYSCFG0 = CRCSRC_NOCRC_gc | RSTPINCFG_GPIO_gc,
//     .SYSCFG1 = SUT_64MS_gc,
//     .CODESIZE = 0x00,
//     .BOOTSIZE = 0xC0
// };

static inline void pgm_word_write(uint32_t address, uint16_t data) {
  __asm__ __volatile__(
      "movw r30, %A0\n\t"
      "out %2, %C0\n\t"
      "movw r0, %A1\n\t"
      "spm\n\t"
      "clr r1\n\t"
      :
      : "r"(address), "r"(data), "I"(_SFR_IO_ADDR(RAMPZ))
      : "r0", "r30", "r31"
  );
}

// ijmp takes a 16-bit word address (covers all 128 KB) and ignores RAMPZ;
// RAMPZ is cleared so the app starts from the reset value.
static inline void pgm_jmp_far(uint16_t word_address) {
  __asm__ __volatile__(
      "out %1, __zero_reg__\n\t"
      "ijmp\n\t"
      :
      : "z"(word_address), "I"(_SFR_IO_ADDR(RAMPZ))
  );
}

static void wait_nvm() {
  while (NVMCTRL.STATUS & (NVMCTRL_EEBUSY_bm | NVMCTRL_FBUSY_bm));
}

static void erase_page(uint32_t address) {
  wait_nvm();
  ccp_write_spm((void*)&NVMCTRL.CTRLA, NVMCTRL_CMD_NONE_gc);
  ccp_write_spm((void*)&NVMCTRL.CTRLA, NVMCTRL_CMD_FLPER_gc);
  pgm_word_write(address, 0xFFFF);
  wait_nvm();
  ccp_write_spm((void*)&NVMCTRL.CTRLA, NVMCTRL_CMD_NONE_gc);
}

static void write_page(uint32_t address, uint8_t* buf) {
  if (address < APP_START || address + PROGMEM_PAGE_SIZE > PROGMEM_SIZE) {
    compiler_error(
        "Error: flash page 0x%05lX outside app section\n",
        (unsigned long)address
    );
  }
  usart_pause_rx(2);
  erase_page(address);
  ccp_write_spm((void*)&NVMCTRL.CTRLA, NVMCTRL_CMD_FLWR_gc);
  for (uint16_t i = 0; i < PROGMEM_PAGE_SIZE; i += 2) {
    uint16_t data = buf[i] | ((uint16_t)buf[i + 1] << 8);
    wait_nvm();
    pgm_word_write(address + i, data);
  }
  wait_nvm();
  ccp_write_spm((void*)&NVMCTRL.CTRLA, NVMCTRL_CMD_NONE_gc);
  usart_resume_rx(2);
  // Read back instead of trusting NVMCTRL.STATUS: catches write-protected
  // sections (e.g. BOOTSIZE fuse mismatch) and any failed erase/write.
  for (uint16_t i = 0; i < PROGMEM_PAGE_SIZE; i++) {
    if (pgm_read_byte_far(address + i) != buf[i]) {
      compiler_error(
          "Error: flash verify failed at 0x%05lX (NVM status 0x%02X)\n",
          (unsigned long)(address + i), NVMCTRL.STATUS
      );
    }
  }
}

static void read_page(uint32_t address, uint8_t* buf) {
  for (uint16_t i = 0; i < PROGMEM_PAGE_SIZE; i++) {
    buf[i] = pgm_read_byte_far(address + i);
  }
}

static bool eof_reached = false;
static bool prev_was_cr = false;

int console_getchar(void) {
  if (eof_reached) return EOF;
  while (1) {
    while (!usart_available(2));
    uint8_t c = usart_getc(2);
    if (c == '\n' && prev_was_cr) {
      prev_was_cr = false;
      continue;
    }
    prev_was_cr = (c == '\r');
    if (c == '\r' || c == '\n') {
      usart_putc(2, '\r');
      usart_putc(2, '\n');
      return '\n';
    } else if (c == '\0' || c == 0x04) {
      eof_reached = true;
      return EOF;
    } else {
      usart_putc(2, c);
      return c;
    }
  }
}

extern void* __brkval;

static uint16_t get_free_ram(void) {
  uint16_t free_memory;
  if ((uint16_t)__brkval == 0) {
    // if malloc hasn't been called, heap starts after bss
    extern int __bss_end;
    free_memory = ((uint16_t)&free_memory) - ((uint16_t)&__bss_end);
  } else {
    // heap has been used, calculate diff between stack pointer and top of heap
    free_memory = ((uint16_t)&free_memory) - ((uint16_t)__brkval);
  }
  return free_memory;
}

#define RAM_PAINT 0xC5

static char* heap_top(void) {
  extern char __heap_start;
  return __brkval ? (char*)__brkval : &__heap_start;
}

// Fill the gap between heap and stack with a known pattern so the deepest
// stack excursion can be measured afterwards with min_free_ram().
static void paint_free_ram(void) {
  char* p = heap_top();
  char* end = (char*)SP - 64;
  while (p < end) *p++ = (char)RAM_PAINT;
}

// Smallest untouched gap between peak heap and deepest stack since
// paint_free_ram(). Because free() can shrink __brkval back below peak heap,
// scan [heap_top() .. SP) for the longest contiguous run of RAM_PAINT.
static uint16_t min_free_ram(void) {
  char* p = heap_top();
  char* end = (char*)SP;
  uint16_t best = 0;
  uint16_t cur = 0;
  while (p < end) {
    if (*p++ == (char)RAM_PAINT) {
      if (++cur > best) best = cur;
    } else {
      cur = 0;
    }
  }
  return best;
}


static uint32_t avr_pc = APP_START;
static uint8_t* current_page_buf = NULL;

static void avr_emit_cb(const char* line) {
#ifdef DEBUG_PRINT_ASM
  printf("%s", line);
#endif
  uint32_t inst;
  int len = dasm_emit(line, &inst);
  if (len < 0) {
    compiler_error("Assembly failed\n");
  }
  if (len > 0) {
    if (avr_pc + (uint32_t)len > PROGMEM_SIZE) {
      compiler_error(
          "Error: program exceeds %lu B of app flash\n",
          (unsigned long)(PROGMEM_SIZE - APP_START)
      );
    }
    for (int i = 0; i < len; i++) {
      uint32_t offset = (avr_pc - APP_START) % PROGMEM_PAGE_SIZE;
      current_page_buf[offset] = (inst >> (i * 8)) & 0xFF;
      avr_pc++;
      if (offset == PROGMEM_PAGE_SIZE - 1) {
        write_page(avr_pc - PROGMEM_PAGE_SIZE, current_page_buf);
        memset(current_page_buf, 0xFF, PROGMEM_PAGE_SIZE);
        dasm_set_active_page(avr_pc - APP_START, current_page_buf);
      }
    }
  }
}


void dasm_read_page_cb(uint32_t page_addr, uint8_t* page_buf) {
  read_page(APP_START + page_addr, page_buf);
}

void dasm_write_page_cb(uint32_t page_addr, uint8_t* page_buf) {
  write_page(APP_START + page_addr, page_buf);
}


int main(void) {
  // Move interrupts to boot section
  ccp_write_io((void*)&CPUINT.CTRLA, CPUINT_IVSEL_bm);

  set_clock();
  usart_console_init(2, CONSOLE_BAUD);

  // Global interrupts enable
  sei();

  _delay_ms(1000);
  // Keep malloc() from handing out memory the stack will need; deep
  // recursion is separately guarded by compiler_check_stack().
  __malloc_margin = COMPILER_STACK_RESERVE;
  current_page_buf = (uint8_t*)malloc(PROGMEM_PAGE_SIZE);
  static jmp_buf err_buf;
  compiler_set_error_buf(&err_buf);

  while (1) {
    if (setjmp(err_buf) != 0) {
      usart_resume_rx(2);
      // Free compiler state first: after an out-of-memory error the heap is
      // still full while we print and drain the rest of the input.
      parser_cleanup();
      dasm_cleanup();
      codegen_cleanup();
      preprocessor_cleanup();
      ast_free_all();
      ast_free_string_pool();
      if (!eof_reached) {
        printf("Compilation failed; discarding input until EOT/NULL...\n");
        while (!eof_reached) {
          while (!usart_available(2));
          uint8_t c = usart_getc(2);
          if (c == '\0' || c == 0x04) eof_reached = true;
        }
      }
      usart_tx_flush(2);
    }

    eof_reached = false;
    prev_was_cr = false;
    memset(current_page_buf, 0xFF, PROGMEM_PAGE_SIZE);
    avr_pc = APP_START;

    printf("Enter C source ending with EOT or NULL.\n");
    printf("Free RAM: %u\n====================\n", get_free_ram());
    paint_free_ram();

    dasm_init();
    dasm_set_base(APP_START);
    dasm_set_active_page(0, current_page_buf);
    codegen_set_emit_cb(avr_emit_cb);
    codegen_prologue();
    dasm_flush_locals();
    preprocessor_init(console_getchar);
    parser_init(preprocessor_getchar);

    ASTNode* decl;
    while ((decl = parse_top_level_declaration()) != NULL) {
      codegen_top_level(decl);
      dasm_flush_locals();
      ast_free_node(decl);
    }
    codegen_epilogue();
    dasm_flush_locals();
    dasm_set_active_page(0, NULL);

    // Flush any remaining partial page
    uint32_t offset = (avr_pc - APP_START) % PROGMEM_PAGE_SIZE;
    if (offset > 0) {
      write_page(avr_pc - offset, current_page_buf);
    }
    printf("\nCodegen RAM low watermark: %u\n", min_free_ram());

    printf("Code generation done. Applying fixups...\n");
    if (dasm_apply_fixups(dasm_read_page_cb, dasm_write_page_cb) < 0) {
      compiler_error("Fixup resolution failed\n");
    }
    break;
  }

  compiler_set_error_buf(NULL);

  // Cleanup dynamically allocated memory before jumping
  parser_cleanup();
  dasm_cleanup();
  codegen_cleanup();
  preprocessor_cleanup();
  ast_free_all();
  ast_free_string_pool();
  free(current_page_buf);
  current_page_buf = NULL;

  printf("Final RAM low watermark: %u\n", get_free_ram());

  printf("Done! Program size: %lu\n", (unsigned long)(avr_pc - APP_START));
  printf("Jumping to app...\n");
  usart_tx_flush(2);
  _delay_ms(1000);

  cli();  // Disable interrupts before jumping
  usart_deinit(2);
  // No .rodata reads past this point: FLMAP no longer maps bootloader flash.
  // Map the app's own 32 KB flash section into data space 0x8000..0xFFFF
  // (section 3 = 0x18000 = the reset default for BOOTSIZE_FUSE=0xC0), so the
  // app sees the same FLMAP it would get after a reset.
  ccp_write_io(
      (void*)&NVMCTRL.CTRLB,
      (NVMCTRL.CTRLB & ~NVMCTRL_FLMAP_gm) |
          (uint8_t)((APP_START >> 15) << NVMCTRL_FLMAP_gp)
  );
  // Restore interrupt vectors to application section (IVSEL = 0)
  ccp_write_io((void*)&CPUINT.CTRLA, 0);

  pgm_jmp_far(APP_START / 2);

  while (1);
}
