// On-device runtime regression tests for C semantics & preprocessor fixes:
// - Cast precedence & uint8_t truncation: *(uint8_t*)p = v, (uint8_t)x + y
// - 8-bit ++ / -- / = / return value high-byte (r25) clearing
// - void* function parameters & void* return types
// - Stack frames and struct member offsets > 63 bytes (16-bit subi/sbci)
// - Preprocessor inline/block comments on #define, 0-arg function macros,
//   quoted ',' / ')' macro args, and non-expansion inside literals/comments
struct USART_struct {
  uint8_t RXDATAL;
  uint8_t RXDATAH;
  uint8_t TXDATAL;
  uint8_t TXDATAH;
  uint8_t STATUS;
  uint8_t CTRLA;
  uint8_t CTRLB;
  uint8_t CTRLC;
  uint16_t BAUD;
};
struct PORT_struct {
  uint8_t DIR;
  uint8_t DIRSET;
  uint8_t DIRCLR;
  uint8_t DIRTGL;
  uint8_t OUT;
  uint8_t OUTSET;
  uint8_t OUTCLR;
  uint8_t OUTTGL;
  uint8_t IN;
};
#define USART2 (*(struct USART_struct*)0x0840)
#define PORTF (*(struct PORT_struct*)0x04A0)

// #define PP_VAL 999
/* #define PP_VAL 888 */
#define PP_VAL 10 // inline comment must not leak into expansion
#define PP_MAGIC() /* block comment */ 0x42 // trailing comment
#define PP_WRAP(ch) (ch)
#define a 999

struct Big {
  uint8_t head;
  uint8_t pad[70];
  uint16_t mid;
  uint8_t pad2[60];
  uint16_t tail;
};

uint8_t g_u8 = 200;
struct Big g_big;
uint8_t fails = 0;

void uinit(void) {
  PORTF.DIRSET = 1;
  USART2.BAUD = 40000;
  USART2.CTRLC = 3;
  USART2.CTRLB = 0xC0;
}

void uputc(uint8_t c) {
  while (!(USART2.STATUS & 0x20));
  USART2.TXDATAL = c;
}

void hexnib(uint16_t v) {
  if (v < 10) {
    uputc('0' + v);
  } else {
    uputc('a' + v - 10);
  }
}

void hex16(uint16_t v) {
  hexnib((v >> 12) & 15);
  hexnib((v >> 8) & 15);
  hexnib((v >> 4) & 15);
  hexnib(v & 15);
}

void check(uint8_t id, int ok, uint16_t got) {
  uputc(id);
  if (ok) {
    uputc('+');
  } else {
    uputc('-');
    hex16(got);
    fails = fails + 1;
  }
  uputc(' ');
}

void poke_u8(void* dst, uint8_t v) { *(uint8_t*)dst = v; }

void* pass_ptr(void* p) { return p; }

uint8_t trunc_ret(int v) { return v; }

void test_casts_and_u8(void) {
  int x = 0x1234;
  uint8_t* p = &g_u8;
  *(uint8_t*)&x = 0x78;
  check('a', x == 0x1278, x);
  check('b', (uint8_t)x + 2 == 0x7A, (uint8_t)x + 2);
  check('c', (uint8_t)x == 0x78, (uint8_t)x);

  g_u8 = 200;
  check('d', ++(*p) == 201, *p);
  check('e', --(*p) == 200, *p);
  check('f', (g_u8 = 0x1234) == 0x34, g_u8);
  check('g', trunc_ret(0x5678) == 0x78, trunc_ret(0x5678));

  poke_u8(pass_ptr(&g_u8), 0xA5);
  check('h', g_u8 == 0xA5, g_u8);
}

void test_large_offsets(void) {
  struct Big local_big;
  int after_big = 0x0011;
  uint8_t after_u8 = 0x22;
  local_big.head = 0x05;
  local_big.mid = 0x1100;
  local_big.tail = 0xCAEE;
  check(
      'i',
      local_big.head == 0x05 && local_big.mid == 0x1100 &&
          local_big.tail + after_big == 0xCAFF && after_u8 == 0x22,
      local_big.tail + after_big
  );

  g_big.mid = 0x2233;
  g_big.tail = 0x4455;
  check('j', g_big.mid == 0x2233 && g_big.tail == 0x4455, g_big.tail);
}

void test_preprocessor(void) {
  int PP_MAGIC = 7;
  check('k', PP_VAL + 5 == 15, PP_VAL + 5);
  check('l', PP_MAGIC() == 0x42 && PP_MAGIC == 7, PP_MAGIC());
  check('m', PP_WRAP(')') == 41 && PP_WRAP(',') == 44, PP_WRAP(')'));
}

int main(void) {
  uinit();
  uputc('\r');
  uputc('\n');
  uputc('[');
  test_casts_and_u8();
  test_large_offsets();
  test_preprocessor();
  uputc(']');
  if (fails == 0) {
    uputc('O');
    uputc('K');
  } else {
    uputc('F');
    uputc('A');
    uputc('I');
    uputc('L');
    hex16(fails);
  }
  uputc('\r');
  uputc('\n');
  while (1);
  return 0;
}
