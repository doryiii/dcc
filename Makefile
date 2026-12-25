CC = gcc
CFLAGS = -Wall -Wextra -Isrc/compiler -Isrc/assembler
COMPILER_SRC = src/compiler/error.c src/compiler/lexer.c src/compiler/ast.c src/compiler/parser.c src/compiler/codegen.c src/compiler/preprocessor.c
ASSEMBLER_SRC = src/assembler/dasm.c
AVR_SRC = src/avr/main.c src/avr/clkctrl.c src/avr/usart.c 
HEADERS = $(wildcard src/compiler/*.h src/assembler/*.h src/avr/*.h)
# BOOTSIZE fuse in 512-byte pages:
#   0xC0 = 96 KB boot / 32 KB app (APP_START = 0x18000)
#   0x80 = 64 KB boot / 64 KB app (APP_START = 0x10000)
BOOTSIZE_FUSE ?= 0xC0
AVR_CFLAGS = -mmcu=avr128db28 -DAVR_TARGET -DF_CPU=24000000U -DBOOTSIZE_FUSE=$(BOOTSIZE_FUSE) -Wl,--defsym,__flmap=1 \
	-ffunction-sections -fdata-sections -Wl,--gc-sections
AVRDUDE_FLAGS = -p avr128db28 -c snap_updi -P usb -B 5
SERIAL_PORT ?= auto
SERIAL_BAUD ?= 2400

.PHONY: all avr load fuses test_device clean
# Delete a test binary if running it fails, so the next `make` re-runs it.
.DELETE_ON_ERROR:

all: dcc dasm avr test_lexer test_parser test_codegen test_preprocessor test_dasm

dcc: src/compiler/main.c $(COMPILER_SRC) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@

dasm: src/assembler/main.c $(ASSEMBLER_SRC) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@

test_lexer: tests/test_lexer.c src/compiler/lexer.c src/compiler/error.c $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@
	./$@

test_parser: tests/test_parser.c $(COMPILER_SRC) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@
	./$@

test_codegen: tests/test_codegen.c $(COMPILER_SRC) $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@
	./$@

test_preprocessor: tests/test_preprocessor.c src/compiler/preprocessor.c src/compiler/error.c $(HEADERS)
	$(CC) $(CFLAGS) $(filter %.c,$^) -o $@
	./$@

test_dasm: tests/test_dasm.c $(ASSEMBLER_SRC) dasm $(HEADERS)
	$(CC) $(CFLAGS) tests/test_dasm.c $(ASSEMBLER_SRC) -o $@
	./$@
	./tests/test_dasm_compare.sh tests/blink.s
	./tests/test_dasm_compare.sh tests/blink.gcc.s

avr: dcc.hex
load: dcc.hex
	avrdude $(AVRDUDE_FLAGS) -Uflash:w:$^

fuses:
	avrdude $(AVRDUDE_FLAGS) -U bootsize:w:$(BOOTSIZE_FUSE):m -U codesize:w:0x00:m -U syscfg1:w:0x0C:m -U bodcfg:w:0x54:m

test_device: dcc dasm dcc.hex
	python3 tests/device/run.py --port $(SERIAL_PORT) --baud $(SERIAL_BAUD) --bootsize-fuse $(BOOTSIZE_FUSE) --avrdude-flags "$(AVRDUDE_FLAGS)"

dcc.hex: dcc.elf
	avr-objcopy -j .text -j .data -j .rodata -O ihex $^ $@
	avr-size $^
	@test $$(avr-objcopy -I ihex -O binary $@ /dev/stdout | wc -c) -le $$(( $(BOOTSIZE_FUSE) * 512 )) || { echo "Error: bootloader exceeds BOOTSIZE_FUSE ($(BOOTSIZE_FUSE) * 512 B)"; rm -f $@; exit 1; }

dcc.elf: $(AVR_SRC) $(COMPILER_SRC) $(ASSEMBLER_SRC) $(HEADERS)
	avr-gcc $(AVR_CFLAGS) -Os $(CFLAGS) -Isrc/avr $(filter %.c,$^) -o $@

clean:
	rm -f test_lexer test_parser test_codegen test_preprocessor test_dasm dcc dasm dcc.elf dcc.hex tests/blink.bin tests/blink.hex
	find src/ -iname "*.o" -delete
