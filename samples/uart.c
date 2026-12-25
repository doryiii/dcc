int main(void) {
  usart_console_init(2, 2400);
  __asm__("sei");
  usart_putc(2, 'a');
  return 1;
}
