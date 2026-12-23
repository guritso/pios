ROOT := ../..
ELF := $(ROOT)/build/screenshot.elf
.PHONY: all check
all: $(ELF)

$(ELF): screenshot.c $(ROOT)/usr/cli.h $(ROOT)/usr/user.h $(ROOT)/usr/user_rt.c $(ROOT)/include/pios/bin.h $(ROOT)/include/pios/display.h $(ROOT)/include/pios/light.h $(ROOT)/include/pios/proc.h $(ROOT)/arch/arm/user.ld
	mkdir -p $(ROOT)/build
	clang --target=arm-none-eabi -fuse-ld=lld -Os -mthumb -march=armv5te -ffreestanding -nostdlib -fno-pie -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -Wall -Wextra -Werror -I$(ROOT)/include -I$(ROOT)/usr -Wl,-T,$(ROOT)/arch/arm/user.ld -Wl,-e,_start -Wl,--gc-sections -Wl,-z,max-page-size=4096 -Wl,--strip-all $< $(ROOT)/usr/user_rt.c -o $@

check: $(ELF)
	cd $(ROOT) && PYTHONPATH=tools uv run --no-project --with unicorn --with pynacl --with pyfatfs --with pillow --with 'setuptools<81' python -B apps/screenshot/check.py
