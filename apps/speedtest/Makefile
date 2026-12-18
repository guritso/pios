# Standalone ELF. Nothing in the kernel build depends on this directory.
ROOT := ../..
ELF := $(ROOT)/build/speedtest.elf $(ROOT)/build/linkdata.elf
.PHONY: all publish
all: $(ELF)

$(ROOT)/build/%.elf: %.c $(ROOT)/usr/cli.h $(ROOT)/include/pios/bin.h $(ROOT)/usr/env.h $(ROOT)/usr/user.h $(ROOT)/usr/user_rt.c $(ROOT)/include/pios/proc.h $(ROOT)/arch/arm/user.ld
	mkdir -p $(ROOT)/build
	clang --target=arm-none-eabi -fuse-ld=lld -Os -mthumb -march=armv5te -ffreestanding -nostdlib -fno-pie -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -Wall -Wextra -Werror -I$(ROOT)/include -I$(ROOT)/usr -Wl,-T,$(ROOT)/arch/arm/user.ld -Wl,-e,_start -Wl,--gc-sections -Wl,-z,max-page-size=4096 -Wl,--strip-all $< $(ROOT)/usr/user_rt.c -o $@

publish: $(ELF)
	cd $(ROOT) && PYTHONPATH=tools python3 -B apps/speedtest/publish.py

.PHONY: check
check: $(ELF)
	cd $(ROOT) && PYTHONPATH=tools uv run --no-project --with unicorn --with pynacl python -B apps/speedtest/check.py
