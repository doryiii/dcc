#include "usart.h"

#include <avr/interrupt.h>
#include <avr/io.h>
#include <avr/pgmspace.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <util/atomic.h>
#include <util/delay.h>

#include "gpio.h"

#define ASCII_XON 0x11
#define ASCII_XOFF 0x13
#define USART_XOFF_HIGH_WATER (USART_RX_BUFSIZE / 2)
#define USART_XON_LOW_WATER (USART_RX_BUFSIZE / 8)

_Static_assert(
    (USART_RX_BUFSIZE & (USART_RX_BUFSIZE - 1)) == 0,
    "USART_RX_BUFSIZE must be a power of 2"
);
_Static_assert(
    (USART_TX_BUFSIZE & (USART_TX_BUFSIZE - 1)) == 0,
    "USART_TX_BUFSIZE must be a power of 2"
);

typedef struct {
  uint8_t* rx_buf;
  uint16_t rx_bufindex;
  uint16_t rx_buflen;
  uint8_t* tx_buf;
  uint8_t tx_bufindex;
  uint8_t tx_buflen;
  uint8_t flow_pending;
  uint8_t rx_activity;
  bool rx_paused_water;
  bool rx_paused_ext;
  bool remote_stopped;
  bool tx_ever_sent;
  uint8_t char_ms;  // Duration of one 10-bit frame, rounded up
} usart_state_t;

static volatile usart_state_t* usart_states[3] = {NULL, NULL, NULL};

volatile USART_t* dev[3] = {
    (USART_t*)0x0800,
    (USART_t*)0x0820,
    (USART_t*)0x0840,
};

static uint8_t usart_console;

static inline void update_flow_locked(uint8_t n) {
  volatile usart_state_t* st = usart_states[n];
  if (!st) return;
  bool should_stop = st->rx_paused_water || st->rx_paused_ext;
  if (should_stop && !st->remote_stopped) {
    st->remote_stopped = true;
    st->flow_pending = ASCII_XOFF;
    dev[n]->CTRLA |= USART_DREIE_bm;
  } else if (!should_stop && st->remote_stopped) {
    st->remote_stopped = false;
    st->flow_pending = ASCII_XON;
    dev[n]->CTRLA |= USART_DREIE_bm;
  }
}

static int usart_putc_f(char c, FILE* stream __attribute__((unused))) {
  if (c == '\n') {
    usart_putc(usart_console, '\r');
  }
  usart_putc(usart_console, c);
  return 0;
}

static FILE usart_stdout =
    FDEV_SETUP_STREAM(usart_putc_f, NULL, _FDEV_SETUP_WRITE);

void usart_console_init(uint8_t n, uint32_t baud) {
  usart_console = n;
  usart_init(n, baud);
  stdout = &usart_stdout;
  stderr = &usart_stdout;
}

void usart_init(uint8_t n, uint32_t baud) {
  if (n >= 3) return;
  if (!usart_states[n]) {
    // Build fully before publishing: ISRs and the NULL checks in the public
    // API treat usart_states[n] != NULL as "ready". NULL is VPORTA on AVR Dx,
    // so an unchecked failed allocation would scribble over I/O registers.
    usart_state_t* st = (usart_state_t*)calloc(1, sizeof(usart_state_t));
    uint8_t* rx = (uint8_t*)malloc(USART_RX_BUFSIZE);
    uint8_t* tx = (uint8_t*)malloc(USART_TX_BUFSIZE);
    if (!st || !rx || !tx) {
      free(st);
      free(rx);
      free(tx);
      return;
    }
    st->rx_buf = rx;
    st->tx_buf = tx;
    usart_states[n] = st;
  }
  usart_states[n]->char_ms = (uint8_t)(10000UL / baud + 1);
  ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
    switch (n) {
      case 0:
        SET_AS_OUTPUT(PORTA, 0);
        SET_AS_INPUT(PORTA, 1);
        break;
      case 1:
        SET_AS_OUTPUT(PORTC, 0);
        SET_AS_INPUT(PORTC, 1);
        break;
      case 2:
        SET_AS_OUTPUT(PORTF, 0);
        SET_AS_INPUT(PORTF, 1);
        break;
    }
    dev[n]->BAUD = (uint16_t)((4UL * F_CPU + baud / 2) / baud);
    dev[n]->CTRLC = USART_CMODE_ASYNCHRONOUS_gc | USART_PMODE_DISABLED_gc |
                    USART_SBMODE_1BIT_gc | USART_CHSIZE_8BIT_gc;
    dev[n]->CTRLB = USART_RXEN_bm | USART_TXEN_bm | USART_RXMODE_NORMAL_gc;
    dev[n]->CTRLA = USART_RXCIE_bm;
  }
}

void usart_deinit(uint8_t n) {
  if (n >= 3) return;
  ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
    dev[n]->CTRLA = 0;
    dev[n]->CTRLB = 0;
    dev[n]->CTRLC = USART_CMODE_ASYNCHRONOUS_gc | USART_PMODE_DISABLED_gc |
                    USART_SBMODE_1BIT_gc | USART_CHSIZE_8BIT_gc;
    dev[n]->BAUD = 0;
    dev[n]->STATUS =
        USART_TXCIF_bm | USART_RXSIF_bm | USART_ISFIF_bm | USART_BDF_bm;
    switch (n) {
      case 0:
        SET_AS_INPUT(PORTA, 0);
        WRITE_LOW(PORTA, 0);
        break;
      case 1:
        SET_AS_INPUT(PORTC, 0);
        WRITE_LOW(PORTC, 0);
        break;
      case 2:
        SET_AS_INPUT(PORTF, 0);
        WRITE_LOW(PORTF, 0);
        break;
    }
  }
  if (usart_states[n]) {
    free(usart_states[n]->rx_buf);
    free(usart_states[n]->tx_buf);
    free((void*)usart_states[n]);
    usart_states[n] = NULL;
  }
  if (n == usart_console) {
    stdout = NULL;
    stderr = NULL;
  }
}

void usart_putc(uint8_t n, char c) {
  if (n >= 3 || !usart_states[n]) return;
  while (usart_states[n]->tx_buflen >= USART_TX_BUFSIZE);
  ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
    volatile usart_state_t* st = usart_states[n];
    uint8_t i = (st->tx_bufindex + st->tx_buflen++) & (USART_TX_BUFSIZE - 1);
    st->tx_buf[i] = (uint8_t)c;
    dev[n]->CTRLA |= USART_DREIE_bm;
  }
}

uint16_t usart_available(uint8_t n) {
  if (n >= 3 || !usart_states[n]) return 0;
  uint16_t len;
  ATOMIC_BLOCK(ATOMIC_RESTORESTATE) { len = usart_states[n]->rx_buflen; }
  return len;
}

void usart_tx_flush(uint8_t n) {
  if (n >= 3 || !usart_states[n]) return;
  volatile usart_state_t* st = usart_states[n];
  // Check everything atomically: the RXC ISR can queue an XOFF/XON (setting
  // DREIE) between separate checks, after the previous byte set TXCIF.
  bool done;
  do {
    ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
      done = !st->flow_pending && !st->tx_buflen &&
             !(dev[n]->CTRLA & USART_DREIE_bm) &&
             (!st->tx_ever_sent || (dev[n]->STATUS & USART_TXCIF_bm));
    }
  } while (!done);
}

uint8_t usart_getc(uint8_t n) {
  if (n >= 3 || !usart_states[n]) return 0;
  uint8_t c = 0;
  ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
    volatile usart_state_t* st = usart_states[n];
    if (st->rx_buflen > 0) {
      c = st->rx_buf[st->rx_bufindex];
      st->rx_bufindex = (st->rx_bufindex + 1) & (USART_RX_BUFSIZE - 1);
      st->rx_buflen--;
      if (st->rx_paused_water && st->rx_buflen <= USART_XON_LOW_WATER) {
        st->rx_paused_water = false;
        update_flow_locked(n);
      }
    }
  }
  return c;
}

void usart_pause_rx(uint8_t n) {
  if (n >= 3 || !usart_states[n]) return;
  ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
    usart_states[n]->rx_paused_ext = true;
    update_flow_locked(n);
  }
  while (usart_states[n]->flow_pending);
  // XOFF is now in TXDATA, possibly behind a byte still in the shift
  // register: give it two frame times to actually reach the sender.
  for (uint8_t i = 0; i < 2 * usart_states[n]->char_ms; i++) _delay_ms(1);

  // Wait for ~10ms of RX line quiet (covers >2 char times at 2400 baud and
  // 10 USB frames at 115200 baud) so no bytes arrive during an NVM flash stall.
  uint8_t idle_ms = 0;
  uint8_t snap = usart_states[n]->rx_activity;
  while (idle_ms < 10) {
    if (usart_available(n) >= USART_RX_BUFSIZE - 16) break;
    _delay_ms(1);
    uint8_t now = usart_states[n]->rx_activity;
    if (now != snap) {
      snap = now;
      idle_ms = 0;
    } else {
      idle_ms++;
    }
  }
}

void usart_resume_rx(uint8_t n) {
  if (n >= 3 || !usart_states[n]) return;
  ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
    usart_states[n]->rx_paused_ext = false;
    update_flow_locked(n);
  }
}

void usart_print(uint8_t n, const char* c) {
  while (*c) usart_putc(n, *(c++));
}

void usart_print_P(uint8_t n, const char* c) {
  for (uint8_t x; (x = pgm_read_byte(c++));) {
    usart_putc(n, x);
  }
}

void usart_write_P(uint8_t n, const char* c, uint32_t len) {
  for (uint32_t i = 0; i < len; i++) {
    uint8_t x = pgm_read_byte(c++);
    usart_putc(n, x);
  }
}

static inline void write_ready_isr(uint8_t n) {
  volatile usart_state_t* st = usart_states[n];
  if (!st) return;
  // Write TXDATAL before clearing TXCIF: clearing first races with the
  // previous frame completing (setting TXCIF while TXDATA is still empty),
  // which would let usart_tx_flush() return while this byte is in flight.
  if (st->flow_pending) {
    dev[n]->TXDATAL = st->flow_pending;
    dev[n]->STATUS = USART_TXCIF_bm;
    st->flow_pending = 0;
    st->tx_ever_sent = true;
    if (st->tx_buflen == 0) {
      dev[n]->CTRLA &= ~USART_DREIE_bm;
    }
    return;
  }
  if (st->tx_buflen > 0) {
    dev[n]->TXDATAL = st->tx_buf[st->tx_bufindex];
    dev[n]->STATUS = USART_TXCIF_bm;
    st->tx_bufindex = (st->tx_bufindex + 1) & (USART_TX_BUFSIZE - 1);
    st->tx_buflen--;
    st->tx_ever_sent = true;
    if (st->tx_buflen == 0 && !st->flow_pending) {
      dev[n]->CTRLA &= ~USART_DREIE_bm;
    }
  } else {
    dev[n]->CTRLA &= ~USART_DREIE_bm;
  }
}
ISR(USART0_DRE_vect, ISR_BLOCK) { write_ready_isr(0); }
ISR(USART1_DRE_vect, ISR_BLOCK) { write_ready_isr(1); }
ISR(USART2_DRE_vect, ISR_BLOCK) { write_ready_isr(2); }

static inline void read_avail_isr(uint8_t n) {
  uint8_t c = dev[n]->RXDATAL;
  volatile usart_state_t* st = usart_states[n];
  if (!st) return;
  st->rx_activity++;
  if (st->rx_buflen < USART_RX_BUFSIZE) {
    uint16_t i = (st->rx_bufindex + st->rx_buflen) & (USART_RX_BUFSIZE - 1);
    st->rx_buf[i] = c;
    st->rx_buflen++;
    if (!st->rx_paused_water && st->rx_buflen >= USART_XOFF_HIGH_WATER) {
      st->rx_paused_water = true;
      update_flow_locked(n);
    }
  }
}
ISR(USART0_RXC_vect, ISR_BLOCK) { read_avail_isr(0); }
ISR(USART1_RXC_vect, ISR_BLOCK) { read_avail_isr(1); }
ISR(USART2_RXC_vect, ISR_BLOCK) { read_avail_isr(2); }
