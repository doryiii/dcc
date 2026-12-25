#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dasm.h"

static uint8_t* host_buffer = NULL;
static void host_read_page(uint32_t page_addr, uint8_t* page_buf) {
  memcpy(page_buf, host_buffer + page_addr, 512);
}
static void host_write_page(uint32_t page_addr, uint8_t* page_buf) {
  memcpy(host_buffer + page_addr, page_buf, 512);
}

void assemble_string(const char* source, uint8_t* buffer, uint32_t* len_out) {
  dasm_init();
  char* str = strdup(source);
  char* line = strtok(str, "\n");
  uint32_t pc = 0;
  while (line) {
    uint32_t inst = 0;
    int len = dasm_emit(line, &inst);
    if (len > 0) {
      for (int i = 0; i < len; i++) {
        buffer[pc + i] = (inst >> (i * 8)) & 0xFF;
      }
      pc += len;
    }
    line = strtok(NULL, "\n");
  }
  free(str);
  host_buffer = buffer;
  dasm_apply_fixups(host_read_page, host_write_page);
  *len_out = pc;
}

int test_dasm_basic() {
  const char* source = "ldi r24, 0x42\nret\n";
  uint8_t buffer[1024] = {0};
  uint32_t len;
  assemble_string(source, buffer, &len);

  uint16_t* code = (uint16_t*)buffer;
  if (code[0] != 0xE482) {
    fprintf(
        stderr,
        "FAIL: test_dasm_basic: ldi r24, 0x42 expected 0xE482, got 0x%04X\n",
        code[0]
    );
    return 1;
  }
  if (code[1] != 0x9508) {
    fprintf(
        stderr, "FAIL: test_dasm_basic: ret expected 0x9508, got 0x%04X\n",
        code[1]
    );
    return 1;
  }

  printf("PASS: test_dasm_basic\n");
  return 0;
}

int test_dasm_labels() {
  const char* source =
      "start:\n"
      "  ldi r24, 1\n"
      "  rjmp start\n";

  uint8_t buffer[1024] = {0};
  uint32_t len;
  assemble_string(source, buffer, &len);

  uint16_t* code = (uint16_t*)buffer;
  if (code[0] != 0xE081) {
    fprintf(
        stderr,
        "FAIL: test_dasm_labels: ldi r24, 1 expected 0xE081, got 0x%04X\n",
        code[0]
    );
    return 1;
  }
  if (code[1] != 0xCFFE) {
    fprintf(
        stderr,
        "FAIL: test_dasm_labels: rjmp start expected 0xCFFE, got 0x%04X\n",
        code[1]
    );
    return 1;
  }

  printf("PASS: test_dasm_labels\n");
  return 0;
}

int test_dasm_or() {
  const char* source = "or r24, r25\n";
  uint8_t buffer[1024] = {0};
  uint32_t len;
  assemble_string(source, buffer, &len);

  uint16_t* code = (uint16_t*)buffer;
  // 0x2800 | ((25 & 0x10) << 5) | ((24 & 0x1F) << 4) | (25 & 0x0F)
  // 0x2800 | 0x0200 | 0x0180 | 0x0009 = 0x2B89
  if (code[0] != 0x2B89) {
    fprintf(
        stderr, "FAIL: test_dasm_or: or r24, r25 expected 0x2B89, got 0x%04X\n",
        code[0]
    );
    return 1;
  }

  printf("PASS: test_dasm_or\n");
  return 0;
}

int test_dasm_new_opcodes() {
  const char* source =
      "nop\n"
      "sei\n"
      "cli\n"
      "inc r24\n"
      "sub r24, r22\n"
      "sbc r25, r23\n"
      "and r24, r22\n"
      "eor r24, r22\n"
      "mul r24, r22\n"
      "com r25\n"
      "neg r24\n"
      "sbci r25, 0xFF\n"
      "lsr r25\n"
      "asr r25\n"
      "ror r24\n"
      "brne .+2\n"
      "rjmp .-2\n"
      "L_target:\n"
      "brge L_target\n"
      "brsh L_target\n";

  uint8_t buffer[1024] = {0};
  uint32_t len = 0;
  assemble_string(source, buffer, &len);

  uint16_t expected[] = {
      0x0000,  // nop
      0x9478,  // sei
      0x94F8,  // cli
      0x9583,  // inc r24
      0x1B86,  // sub r24, r22
      0x0B97,  // sbc r25, r23
      0x2386,  // and r24, r22
      0x2786,  // eor r24, r22
      0x9F86,  // mul r24, r22
      0x9590,  // com r25
      0x9581,  // neg r24
      0x4F9F,  // sbci r25, 0xFF
      0x9596,  // lsr r25
      0x9595,  // asr r25
      0x9587,  // ror r24
      0xF409,  // brne .+2 (k = +1)
      0xCFFF,  // rjmp .-2 (k = -1)
      0xF7FC,  // brge L_target (k = -1)
      0xF7F0,  // brsh L_target (k = -2)
  };

  uint16_t* code = (uint16_t*)buffer;
  size_t count = sizeof(expected) / sizeof(expected[0]);
  if (len != count * 2) {
    fprintf(
        stderr, "FAIL: test_dasm_new_opcodes: expected len %zu, got %u\n",
        count * 2, len
    );
    return 1;
  }
  for (size_t i = 0; i < count; i++) {
    if (code[i] != expected[i]) {
      fprintf(
          stderr,
          "FAIL: test_dasm_new_opcodes[%zu]: expected 0x%04X, got 0x%04X\n", i,
          expected[i], code[i]
      );
      return 1;
    }
  }
  printf("PASS: test_dasm_new_opcodes\n");
  return 0;
}

int test_dasm_errors() {
  uint32_t inst = 0;
  dasm_init();
  if (dasm_emit("bogus_op r24", &inst) >= 0) {
    fprintf(stderr, "FAIL: expected error on unknown mnemonic\n");
    return 1;
  }
  if (dasm_emit("ldi r0, 1", &inst) >= 0) {
    fprintf(stderr, "FAIL: expected error on ldi r0\n");
    return 1;
  }
  if (dasm_emit("adiw r28, 64", &inst) >= 0) {
    fprintf(stderr, "FAIL: expected error on adiw > 63\n");
    return 1;
  }
  const char* bad_imm[] = {"ldi r24, 256", "ldi r24, -129", "subi r24, 0x1FF",
                           "std Y+65536, r24", "out 65536, r24"};
  for (size_t i = 0; i < sizeof(bad_imm) / sizeof(*bad_imm); i++) {
    if (dasm_emit(bad_imm[i], &inst) >= 0) {
      fprintf(stderr, "FAIL: expected range error on '%s'\n", bad_imm[i]);
      return 1;
    }
  }
  if (dasm_emit("ldi r24, -1", &inst) != 2 || inst != 0xEF8F) {
    fprintf(stderr, "FAIL: ldi r24, -1 should encode as 0xEF8F\n");
    return 1;
  }

  uint8_t buf[512] = {0};
  host_buffer = buf;
  dasm_init();
  dasm_emit("rjmp missing_label", &inst);
  buf[0] = inst & 0xFF;
  buf[1] = (inst >> 8) & 0xFF;
  if (dasm_apply_fixups(host_read_page, host_write_page) >= 0) {
    fprintf(stderr, "FAIL: expected error on undefined symbol\n");
    return 1;
  }

  dasm_cleanup();
  printf("PASS: test_dasm_errors\n");
  return 0;
}

int test_dasm_call_jmp_and_base() {
  // Place a forward `call` right at byte offset 510 so its 2 words span the
  // 512-byte flash page boundary, with non-zero base 0x18000 (word 0xC000) and
  // target past +4 KB (byte offset 5000 -> abs 0x19388 -> word 0xC9C4).
  uint8_t buf[6144] = {0};
  host_buffer = buf;
  dasm_init();
  dasm_set_base(0x18000);

  uint32_t pc = 0;
  uint32_t inst = 0;
  int len = dasm_emit("back_fn:\n    ret\n", &inst);
  buf[pc] = inst & 0xFF;
  buf[pc + 1] = (inst >> 8) & 0xFF;
  pc += len;

  while (pc < 506) {
    len = dasm_emit("    nop\n", &inst);
    buf[pc] = inst & 0xFF;
    buf[pc + 1] = (inst >> 8) & 0xFF;
    pc += len;
  }

  // Backward jmp at pc=506 to back_fn (offset 0 -> abs 0x18000 -> word 0xC000)
  len = dasm_emit("    jmp back_fn\n", &inst);
  for (int i = 0; i < len; i++) buf[pc + i] = (inst >> (i * 8)) & 0xFF;
  pc += len;

  // Forward call at pc=510 (spans page 0 [510..511] and page 1 [512..513])
  len = dasm_emit("    call far_fn\n", &inst);
  for (int i = 0; i < len; i++) buf[pc + i] = (inst >> (i * 8)) & 0xFF;
  pc += len;

  while (pc < 5000) {
    len = dasm_emit("    nop\n", &inst);
    buf[pc] = inst & 0xFF;
    buf[pc + 1] = (inst >> 8) & 0xFF;
    pc += len;
  }
  len = dasm_emit("far_fn:\n    ret\n", &inst);
  buf[pc] = inst & 0xFF;
  buf[pc + 1] = (inst >> 8) & 0xFF;
  pc += len;

  if (dasm_apply_fixups(host_read_page, host_write_page) < 0) {
    fprintf(stderr, "FAIL: test_dasm_call_jmp_and_base: fixups failed\n");
    return 1;
  }

  uint16_t* w = (uint16_t*)buf;
  // jmp 0x18000 (word 0xC000) at byte 506 (word 253)
  if (w[253] != 0x940C || w[254] != 0xC000) {
    fprintf(
        stderr,
        "FAIL: backward jmp mismatch: got 0x%04X 0x%04X\n",
        w[253], w[254]
    );
    return 1;
  }
  // call 0x19388 (word 0xC9C4) at byte 510 (word 255..256 across page boundary)
  if (w[255] != 0x940E || w[256] != 0xC9C4) {
    fprintf(
        stderr,
        "FAIL: page-crossing forward call mismatch: got 0x%04X 0x%04X\n",
        w[255], w[256]
    );
    return 1;
  }

  dasm_cleanup();
  printf("PASS: test_dasm_call_jmp_and_base\n");
  return 0;
}

int test_dasm_local_label_scoping() {
  // Two functions that both define and jump to `.L0` (forward in-page +
  // backward), verifying active-page in-RAM patching and local symbol flushing.
  uint8_t page[512];
  memset(page, 0xFF, sizeof(page));
  host_buffer = page;
  dasm_init();
  dasm_set_active_page(0, page);

  const char* lines[] = {
      ".global fn1\n",
      "fn1:\n",
      "    rjmp .L0\n",  // pc=0 -> forward to pc=4 (k = +1 -> 0xC001)
      "    nop\n",       // pc=2
      ".L0:\n",
      "    rjmp .L0\n",  // pc=4 -> backward to pc=4 (k = -1 -> 0xCFFF)
      "    ret\n",       // pc=6
      ".global fn2\n",
      "fn2:\n",
      "    rjmp .L0\n",  // pc=8 -> forward to pc=14 (k = +2 -> 0xC002)
      "    nop\n",       // pc=10
      "    nop\n",       // pc=12
      ".L0:\n",
      "    ret\n",       // pc=14
  };
  uint32_t pc = 0;
  for (size_t i = 0; i < sizeof(lines) / sizeof(lines[0]); i++) {
    uint32_t inst = 0;
    int len = dasm_emit(lines[i], &inst);
    if (len < 0) {
      fprintf(stderr, "FAIL: test_dasm_local_label_scoping emit failed\n");
      return 1;
    }
    for (int b = 0; b < len; b++) page[pc + b] = (inst >> (b * 8)) & 0xFF;
    pc += len;
  }
  dasm_flush_locals();
  dasm_set_active_page(0, NULL);

  // Notice: we check `page` BEFORE dasm_apply_fixups() to prove in-page `.L0`
  // forward fixups were already patched directly in RAM and freed!
  uint16_t* w = (uint16_t*)page;
  if (w[0] != 0xC001 || w[2] != 0xCFFF || w[4] != 0xC002) {
    fprintf(
        stderr,
        "FAIL: test_dasm_local_label_scoping: got 0x%04X 0x%04X 0x%04X\n",
        w[0], w[2], w[4]
    );
    return 1;
  }

  dasm_cleanup();
  printf("PASS: test_dasm_local_label_scoping\n");
  return 0;
}

int main() {
  int failed = 0;
  failed += test_dasm_basic();
  failed += test_dasm_labels();
  failed += test_dasm_or();
  failed += test_dasm_new_opcodes();
  failed += test_dasm_errors();
  failed += test_dasm_call_jmp_and_base();
  failed += test_dasm_local_label_scoping();
  return failed > 0 ? 1 : 0;
}
