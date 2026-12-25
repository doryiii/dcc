*Don't want to install a toolchain onto your computer to work with AVR chips?
Well I have just the thing for you!*

**D**ory's **C** **C**ompiler is a small (30KB), streaming C compiler and
assembler designed to run natively on the **AVR128DB28** microcontroller.
It operates as a bootloader, receiving C source code over UART and compiling
it directly into the application flash area.

- Runs both on host PC and natively on the AVR hardware.
- When running on the avr128db28, it acts as a bootloader that compiles C source
  via UART to machine code on the target chip and runs it.
- In its current state, uses less than 30KB of flash.

*Why AVR128DB28?* That's the chip I have on hand

![Sending C code via UART and executing](uart.png)

## Hardware Configuration (AVR128DB28)

- **BOOTSIZE** fuse needs to be set to `0xC0` (96KB reserved for the bootloader,
  with 32KB for application code). Keeping a 96KB/32KB split allows the entire
  32KB application section (`0x18000..0x1FFFF`) to map into AVR128DB28's 32KB
  `FLMAP` data-space window without complicated bank switching.
- **Clock** is hardcoded to 24MHz internal oscillator.
- **Communication** is hardcoded to USART2 @ 2400 Baud (pins PF0 and PF1).

*Why the low BAUD rate?* The compiler needs to compile things. If a whole
program is pasted into fast UART, there's a high chance that the UART rx buffer
will fill up faster than the compiler can consume it, leading to dropped chars.

The compiler supports a very small subset of C:
- Types: `int`, `void`, `uint8_t`, `uint16_t`.
- Memory-mapped IO via `struct` pointers and member access (`.`).
- Control Flow: `if/else`, `while`, `for`, function calls, `return`.
- Operators:
    - Arithmetic: `+`, `-`, `*`,
    - Logical/Bitwise: `&&`, `||`, `!`, `&`, `|`, `^`, `<<`, `>>`.
    - Comparison: `==`, `!=`, `<`, `>`, `<=`, `>=`.
    - Pointer: Dereference (`*`) and Address-of (`&`).
    - Increment/Decrement: `++`, `--`.
- Preprocessor: Simple `#define` macros (without arguments).

Notable limitations:
- Integer division and any kind of floating point math.
- x++ behaves exactly the same as ++x (they both return the new value).
- The compiler currently keeps the AST of each top-level (structs, functions,
  global variables) in internal SRAM, with each node taking up 14 bytes,
  practically limiting the amount of nodes for the largest function to ~900
  nodes after drivers overhead and identifier names list, given the
  avr128db28's 16KB SRAM. Future expansion may include external SRAM support.
- The compiler is not self-hosting and likely never will be: no AVR code can
  modify the code area it is currently executing from, and the boot section can
  only be modified by an external programmer.

## Usage

### For PC

`make && ./dcc samples/blink.c | ./dasm -h blink.hex`

The output hex or bin file can then be flashed with avrdude.

### For the AVR128DB28

0. Ensure you have the avr-gcc toolchain installed.
1. Modify `Makefile` for your setup of programmer and board.
2. `make avr && make load`
3. Connect to USART2 (TX=PF0, RX=PF1) at 2400 baud (`screen /dev/ttyACM0 2400`)
4. Send your C source code then end the transmission with a null byte (`\0`)
   or `Ctrl+D` if using `screen`.
5. The compiler will report progress and jump to the application.

The included `blink.c` test program rapidly altenates flashing PA7 and PC2.

