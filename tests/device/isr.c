// On-device runtime test for nested ISR macro expansion, the 42-slot vector
// table, IVSEL=0 & USART2 teardown before app jump, RTC_PIT + USART2_RXC
// interrupts, and ISR register preservation while foreground math runs.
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
#define RTC_PITCTRLA (*(volatile uint8_t*)0x0150)
#define RTC_PITSTATUS (*(volatile uint8_t*)0x0151)
#define RTC_PITINTCTRL (*(volatile uint8_t*)0x0152)
#define RTC_PITINTFLAGS (*(volatile uint8_t*)0x0153)
#define CPUINT_CTRLA (*(volatile uint8_t*)0x0110)

#define ISR(v) void v(void)
#define RTC_PIT_vect __vector_6
#define USART2_RXC_vect __vector_38

volatile uint16_t ticks;
volatile uint8_t rx_count;
volatile uint8_t last_rx;
uint16_t bad;

ISR(RTC_PIT_vect) {
  ticks++;
  RTC_PITINTFLAGS = 1;
}

ISR(USART2_RXC_vect) {
  last_rx = USART2.RXDATAL;
  rx_count++;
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

int work(int a, int b) {
  int x = a * b;
  int y = x ^ 0x5A5A;
  return (y >> 2) + (x & 0x00FF);
}

int main(void) {
  uint16_t last = 0;
  uint16_t now = 0;
  int expect = work(123, 45);
  PORTF.DIRSET = 1;
  USART2.BAUD = 40000;
  USART2.CTRLC = 3;
  USART2.CTRLB = 0xC0;
  USART2.CTRLA = 0x80;
  uputc('I');
  uputc('V');
  hex16(CPUINT_CTRLA);
  uputc('\r');
  uputc('\n');
  while (RTC_PITSTATUS);
  RTC_PITINTCTRL = 1;
  RTC_PITCTRLA = 0x49;
  __asm__("sei");
  while (1) {
    if (work(123, 45) != expect) {
      bad++;
    }
    now = ticks;
    if (now - last >= 32) {
      last = now;
      uputc('T');
      hex16(now);
      uputc(' ');
      uputc('R');
      hex16(rx_count);
      uputc(' ');
      uputc('L');
      hex16(last_rx);
      uputc(' ');
      uputc('B');
      hex16(bad);
      uputc('\r');
      uputc('\n');
    }
  }
  return 0;
}
