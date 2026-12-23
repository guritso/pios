ROOT := ../..
OUT := $(ROOT)/build/pifetch.elf
.PHONY: all check check-pty
all: $(OUT)

$(OUT): pifetch.c $(ROOT)/usr/user.h $(ROOT)/usr/env.h $(ROOT)/usr/user_rt.c $(ROOT)/include/pios/bin.h $(ROOT)/include/pios/tty.h $(ROOT)/include/pios/proc.h $(ROOT)/include/pios/termios.h $(ROOT)/arch/arm/user.ld
	mkdir -p $(dir $@)
	clang --target=arm-none-eabi -fuse-ld=lld -Os -mthumb -march=armv5te -ffreestanding -nostdlib -fno-pie -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -Wall -Wextra -Werror -I$(ROOT)/include -I$(ROOT)/usr -Wl,-T,$(ROOT)/arch/arm/user.ld -Wl,-e,_start -Wl,--gc-sections -Wl,-z,max-page-size=4096 -Wl,--strip-all $< $(ROOT)/usr/user_rt.c -o $@

check: $(OUT)
	cd $(ROOT) && PYTHONPATH=tools uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B apps/pifetch/check.py

check-pty: $(OUT)
	cd $(ROOT) && PYTHONPATH=tools uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B apps/pifetch/pty_check.py
