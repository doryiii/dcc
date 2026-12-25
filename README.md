*Don't want to install a toolchain onto your computer to work with AVR chips?
Well I have just the thing for you!*

**D**ory's **C** **C**ompiler is a small (~50KB), streaming C compiler and
assembler designed to run natively on the **AVR128DB28** microcontroller.
It operates as a bootloader, receiving C source code over UART and compiling
it directly into the application flash area.

- Runs both on host PC and natively on the AVR hardware.
- When running on the avr128db28, it acts as a bootloader that compiles C source
  via UART to machine code on the target chip and runs it.
- In its current state, uses ~50KB of flash.

*Why AVR128DB28?* That's the chip I have on hand

![Sending C code via UART and executing](uart.png)

## Hardware Configuration (AVR128DB28)

- **BOOTSIZE** fuse needs to be set to `0xC0` (96KB reserved for the bootloader,
  with 32KB for application code). Keeping a 96KB/32KB split allows the entire
  32KB application section (`0x18000..0x1FFFF`) to map into AVR128DB28's 32KB
  `FLMAP` data-space window.
- **Clock** is hardcoded to 24MHz internal oscillator.
- **Communication** is hardcoded to USART2 @ 2400 Baud (pins PF0 and PF1).

*Why the low BAUD rate?* The compiler needs to compile things. If a whole
program is pasted into fast UART without flow control enabled on the host, the
UART RX buffer can fill up faster than the compiler consumes it, leading to
dropped chars. (Enabling `XON`/`XOFF` on the sender also lets the bootloader
pause incoming bytes during flash page writes.)

The compiler supports a small, self-contained subset of C:
- Types & Qualifiers: `int`, `void`, `uint8_t`, `uint16_t`, pointers (including
  `void*`), 1D arrays (`T a[N]`), `struct` definitions, `volatile`, and
  `(type)` casts.
- Variables & Scoping: Global variables (zero-initialized `.bss`, constant
  initializers, and `{...}` global array initializers) and block-scoped locals
  (`{ ... }`, `for (T i = ...; ...)`).
- Memory-mapped IO via `struct` pointers (`(*(struct PORT_struct*)0x0400).OUT`)
  and member access (`.`).
- Control Flow & Functions: `if/else`, `while`, `for`, function prototypes and
  definitions, function calls, `return`.
- Interrupts & Inline Assembly: Full 42-slot AVR128DB28 interrupt vector table
  (`__vector_1..__vector_41` with automatic register/`SREG` save/restore and
  `reti`) and `__asm__("...")`.
- Operators:
    - Arithmetic: `+`, `-` (binary and unary), `*`.
    - Logical/Bitwise: `&&`, `||`, `!`, `&`, `|`, `^`, `<<`, `>>` (signed and
      unsigned).
    - Comparison: `==`, `!=`, `<`, `>`, `<=`, `>=` (signed and unsigned).
    - Pointer & Array: Dereference (`*`), Address-of (`&`), Subscripting
      (`a[i]`), and scaled pointer arithmetic (`p + n`, `p - n`, `p1 - p2`,
      `p++`, `p--`).
    - Increment/Decrement: `++`, `--`.
- Preprocessor: Object-like and function-like `#define` macros.

Notable limitations:
- Integer division (`/`, `%`) and any kind of floating point math.
- `x++` behaves exactly the same as `++x` (they both return the new value).
- Structs cannot be copied, passed, or returned by value (use pointers or member
  access), and `->` is not supported yet (use `(*p).member`).
- String literals are currently only supported inside `__asm__("...")`.
- The compiler streams one top-level declaration (struct, global variable, or
  function) at a time in internal SRAM, with each `ASTNode` taking 15 bytes
  (plus allocator headers), practically limiting the largest single function to
  ~750–800 AST nodes in the avr128db28's 16KB SRAM. Future expansion may include
  external SRAM support.
- The compiler is not self-hosting and likely never will be: no AVR code can
  modify the code area it is currently executing from, and the boot section can
  only be modified by an external programmer.

## Usage

### For PC

`make && ./dcc samples/blink.c | ./dasm -h blink.hex`

The output hex or bin file can then be flashed with avrdude (pass
`--base 0x18000` to `dasm` if assembling for the application section alongside
the bootloader rather than standalone at `0x00000`).

### For the AVR128DB28

0. Ensure you have the `avr-gcc` toolchain and `avrdude` installed.
1. Modify `Makefile` for your setup of programmer and board (`AVRDUDE_FLAGS`,
   `BOOTSIZE_FUSE`).
2. `make fuses && make avr && make load`
3. Connect to USART2 (TX=PF0, RX=PF1) at 2400 baud (`screen /dev/ttyACM0 2400`).
4. Send your C source code then end the transmission with a null byte (`\0`)
   or `Ctrl+D` if using `screen`.
5. The compiler will report progress and jump to the application (or report any
   compile error and prompt for a new program).

Run `make test_device` to execute the automated on-device test suite over UPDI
and UART.

The included `blink.c` test program rapidly alternates flashing PA7 and PC2.

