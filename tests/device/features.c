// On-device runtime test for globals (.bss + constant/pointer initializers),
// top-level structs, volatile, signed/unsigned/pointer comparisons, operators,
// and rcall + far startup calls (>4 KB binary).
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

struct Pair {
  uint8_t a;
  uint16_t b;
};

uint16_t zeroed;
uint8_t zeroed8;
volatile uint8_t vflag;
int counter = 0x1234;
uint8_t small = 200;
int* counter_ptr = &counter;
int folded = 3 * 4 + 1;
struct Pair pair;
struct Pair* pair_ptr = &pair;
uint16_t big = 40000;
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

void test_globals(void) {
  check('a', zeroed == 0, zeroed);
  check('b', zeroed8 == 0, zeroed8);
  check('c', counter == 0x1234, counter);
  check('d', small == 200, small);
  check('e', *counter_ptr == 0x1234, *counter_ptr);
  check('f', folded == 13, folded);
  check('g', pair.a == 0, pair.a);
  check('h', pair.b == 0, pair.b);
  pair.a = 7;
  pair.b = 0xBEEF;
  check('i', (*pair_ptr).a == 7, (*pair_ptr).a);
  check('j', (*pair_ptr).b == 0xBEEF, (*pair_ptr).b);
  counter++;
  check('k', *counter_ptr == 0x1235, *counter_ptr);
  vflag = 5;
  check('l', vflag == 5, vflag);
}

void test_compare(void) {
  uint16_t u = big;
  int s = -5;
  int* p1 = &counter;
  int* p2 = &folded;
  check('m', u > 1000, u);
  check('n', u >= 40000, u);
  check('o', !(u < 1000), u);
  check('p', s < 0, s);
  check('q', s < 3, s);
  check('r', !(s > 0), s);
  check('s', p1 != p2, p1);
}

void test_ops(void) {
  int a = 300;
  int b = -7;
  uint16_t u = 0x8000;
  check('t', -a == -300, -a);
  check('u', a * 3 == 900, a * 3);
  check('v', b * 6 == -42, b * 6);
  check('w', (b >> 1) == -4, b >> 1);
  check('x', (u >> 4) == 0x0800, u >> 4);
  check('y', (0x0F0F & 0x00FF) == 0x000F, 0x0F0F & 0x00FF);
  check('z', (0x0F00 | 0x00F0) == 0x0FF0, 0x0F00 | 0x00F0);
  check('A', (0x00FF ^ 0x0F0F) == 0x0FF0, 0x00FF ^ 0x0F0F);
  check('B', (1 << 10) == 1024, 1 << 10);
  check('C', (a && b) == 1, a && b);
  check('D', (0 || b) == 1, 0 || b);
  check('E', (0 && a) == 0, 0 && a);
  check('F', !a == 0, !a);
  check('G', !0 == 1, !0);
}

int main(void) {
  uinit();
  uputc('\r');
  uputc('\n');
  uputc('[');
  test_globals();
  test_compare();
  test_ops();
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
