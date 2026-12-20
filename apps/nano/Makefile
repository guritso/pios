# Standalone ELF. Nothing in the kernel build depends on this directory.
ROOT := ../..
ELF := $(ROOT)/build/nano.elf
.PHONY: all check
all: $(ELF)

$(ROOT)/build/%.elf: %.c $(ROOT)/usr/cli.h $(ROOT)/include/pios/bin.h $(ROOT)/usr/env.h $(ROOT)/usr/user.h $(ROOT)/usr/user_rt.c $(ROOT)/include/pios/proc.h $(ROOT)/arch/arm/user.ld
	mkdir -p $(ROOT)/build
	clang --target=arm-none-eabi -fuse-ld=lld -Os -ffunction-sections -fdata-sections -mthumb -march=armv5te -ffreestanding -nostdlib -fno-pie -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -Wall -Wextra -Werror -I$(ROOT)/include -I$(ROOT)/usr -Wl,-T,$(ROOT)/arch/arm/user.ld -Wl,-e,_start -Wl,--gc-sections -Wl,-z,max-page-size=4096 -Wl,--strip-all $< $(ROOT)/usr/user_rt.c $(ROOT)/build/nano-hash.o -o $@

$(ELF): $(ROOT)/build/nano-hash.o blocks.h $(ROOT)/crypto/monocypher.c $(ROOT)/crypto/monocypher.h $(ROOT)/include/pios/multitap.h $(ROOT)/drivers/video/font.h
check: all
	cd $(ROOT) && PYTHONPATH=tools uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B apps/nano/check.py

$(ROOT)/build/nano-hash.o: $(ROOT)/crypto/monocypher.c $(ROOT)/crypto/monocypher.h
	mkdir -p $(ROOT)/build
	clang --target=arm-none-eabi -c -marm -march=armv5te -Os -ffunction-sections -fdata-sections -ffreestanding $< -o $@
