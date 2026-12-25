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

struct Pair {
  uint8_t tag;
  uint16_t val;
};

struct Big {
  uint8_t head;
  uint8_t pad[70];
  uint16_t mid;
  uint8_t pad2[60];
  uint16_t tail;
};

uint8_t g_u8 = 200;
int g_nums[4] = {100, 200, 0, 400};
int* g_p1 = &g_nums[1];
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

uint16_t sum_u16(uint16_t arr[], uint8_t n) {
  uint16_t s = 0;
  for (uint8_t i = 0; i < n; i++) {
    s = s + arr[i];
  }
  return s;
}

void test_ptr_arith(void) {
  int* p = g_p1;
  struct Pair items[3];
  struct Pair* sp = items;

  check(
      'n',
      g_nums[0] == 100 && g_nums[2] == 0 && g_nums[3] == 400 && *g_p1 == 200,
      *g_p1
  );
  p++;
  p++;
  check(
      'o',
      *p == 400 && *(p - 3) == 100 && *(2 + g_nums) == 0 &&
          (p - g_nums) == 3,
      *p
  );

  items[0].tag = 1;
  items[0].val = 0x1111;
  items[2].tag = 9;
  items[2].val = 0x4321;
  sp++;
  sp++;
  check('r', (*sp).tag == 9 && (*sp).val == 0x4321, (*sp).val);
}

void test_arrays(void) {
  uint16_t loc[4];
  uint8_t ring[8];
  uint8_t head = 6;

  loc[0] = 1000;
  loc[1] = 2000;
  loc[2] = 3000;
  loc[3] = 400;
  loc[3]++;
  check('p', sum_u16(loc, 4) == 6401, sum_u16(loc, 4));

  g_big.pad[0] = 0x11;
  g_big.pad[69] = 0x99;
  check(
      'q',
      g_big.pad[0] == 0x11 && g_big.pad[69] == 0x99,
      g_big.pad[69]
  );

  for (uint8_t k = 0; k < 4; k++) {
    ring[head] = 10 + k;
    head = (head + 1) & 7;
  }
  check(
      's',
      ring[6] == 10 && ring[7] == 11 && ring[0] == 12 && ring[1] == 13,
      ring[1]
  );
}

void test_block_scopes(void) {
  int x = 0x1230;
  int inner_seen = 0;
  {
    uint8_t x = 0x50;
    uint8_t tmp1[40];
    tmp1[39] = 1;
    x = x + tmp1[39];
    inner_seen = x;
  }
  {
    uint8_t tmp2[40];
    tmp2[39] = 2;
    inner_seen = inner_seen + tmp2[39];
  }
  for (uint8_t i = 0; i < 3; i++) {
    x++;
  }
  for (uint8_t i = 0; i < 4; i++) {
    x++;
  }
  check('t', inner_seen == 0x53 && x == 0x1237, x);
}

void test_unsigned_shift(void) {
  uint16_t u = 0xF123;
  check(
      'u',
      ((u & 0xF000) >> 12) == 0x000F && ((u | 0x8000) >> 8) == 0x00F1 &&
          (0x8000 >> 4) == 0x0800,
      (u & 0xF000) >> 12
  );
}

int* nums_at(uint8_t i);
uint16_t big_u16(void);

void test_call_types(void) {
  int* p = &g_nums[1] + 2;
  *nums_at(2) = 0x1234;
  check(
      'v',
      g_nums[2] == 0x1234 && nums_at(0)[3] == 400 && *p == 400 &&
          &g_nums[3] - &g_nums[0] == 3 && big_u16() > 1000,
      g_nums[2]
  );
  g_nums[2] = 0;
}

int* nums_at(uint8_t i) { return &g_nums[i]; }

uint16_t big_u16(void) { return 40000; }

void test_flmap(void) {
  // The bootloader hands over with FLMAP mapping the app's flash section at
  // data address 0x8000, so the first app word (`jmp __init`) reads back.
  uint8_t* app = (uint8_t*)0x8000;
  check('w', app[0] == 0x0C && app[1] == 0x94, app[1]);
}

void test_lexer_literals(void) {
  __asm__("nop\n\tnop");
  check(
      'x', '\x41' == 0x41 && '\033' == 27 && 010 == 8 && 40000U == 0x9C40,
      '\x41'
  );
}

int main(void) {
  uinit();
  uputc('\r');
  uputc('\n');
  uputc('[');
  test_casts_and_u8();
  test_large_offsets();
  test_preprocessor();
  test_ptr_arith();
  test_arrays();
  test_block_scopes();
  test_unsigned_shift();
  test_call_types();
  test_flmap();
  test_lexer_literals();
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
