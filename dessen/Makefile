# Builds the dessen app into the plugin folder.
#   make DESSEN=/path/to/dessen        build app.bin
#   make test DESSEN=/path/to/dessen   build it and check it on the desktop runner
# Needs a dessen checkout (https://github.com/Free-Ink/dessen) on the version the
# firmware is built with, and a RISC-V GCC such as PlatformIO's.

DESSEN ?= ../../dessen
RISCV ?= $(HOME)/.platformio/packages/toolchain-riscv32-esp/bin/riscv32-esp-elf-
APP = ../wallpapers.crosspoint-plugin/app.bin

CFLAGS = -march=rv32im -mabi=ilp32 -Os -ffreestanding -nostdlib -mno-relax -fno-tree-loop-distribute-patterns \
         -Wall -Wextra -I$(DESSEN)/sdk -T $(DESSEN)/sdk/app.ld -Wl,--defsym=APP_STACK=6144

.PHONY: all test clean

all: $(APP)

$(DESSEN)/sdk/dessen_calls.h:
	python3 $(DESSEN)/tools/gen_api.py

$(APP): wallpapers.c $(DESSEN)/sdk/dessen_calls.h
	@mkdir -p build
	$(RISCV)gcc $(CFLAGS) $(DESSEN)/sdk/crt0.S $(DESSEN)/sdk/rt.c wallpapers.c -o build/wallpapers.elf
	$(RISCV)objcopy -O binary build/wallpapers.elf $@

test: $(APP)
	cd .. && DESSEN_RUNNER=$(abspath $(DESSEN))/build/dessen python3 -m unittest tests.test_dessen_app

clean:
	rm -rf build
