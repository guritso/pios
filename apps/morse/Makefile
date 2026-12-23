# Standalone PiOS keypad-light Morse package.
ROOT := ../..
OUT := $(ROOT)/build/morse-demo/morse-package.elf
.PHONY: all
all: $(OUT)
$(OUT): morse.c $(ROOT)/include/pios/light.h $(ROOT)/include/pios/bin.h $(ROOT)/include/pios/proc.h $(ROOT)/usr/user.h $(ROOT)/usr/user_rt.c $(ROOT)/arch/arm/user.ld
	mkdir -p $(dir $@)
	clang --target=arm-none-eabi -fuse-ld=lld -Os -mthumb -march=armv5te -ffreestanding -nostdlib -fno-pie -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -Wall -Wextra -Werror -I$(ROOT)/include -I$(ROOT)/usr -Wl,-T,$(ROOT)/arch/arm/user.ld -Wl,-e,_start -Wl,--gc-sections -Wl,-z,max-page-size=4096 -Wl,--strip-all $< $(ROOT)/usr/user_rt.c -o $@
