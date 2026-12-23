ROOT := ../..
ELF := $(ROOT)/build/desktop.elf
ARM := clang --target=arm-none-eabi -fuse-ld=lld
FLAGS := -Os -mthumb -march=armv5te -ffreestanding -nostdlib -fno-pie -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -Wall -Wextra -Werror -I$(ROOT)/include -I$(ROOT)/usr
LDFLAGS := -Wl,-T,$(ROOT)/arch/arm/user.ld -Wl,-e,_start -Wl,--gc-sections -Wl,-z,max-page-size=4096 -Wl,--strip-all

.PHONY: all check
all: $(ELF)
$(ELF): desktop.c $(ROOT)/drivers/video/font.h $(ROOT)/usr/user_rt.c $(ROOT)/usr/user.h $(ROOT)/usr/env.h $(ROOT)/usr/graphics.h $(ROOT)/include/pios/input.h $(ROOT)/include/pios/clock.h $(ROOT)/include/pios/wm.h $(ROOT)/include/pios/proc.h
	mkdir -p $(@D)
	$(ARM) $(FLAGS) $(LDFLAGS) $< $(ROOT)/usr/user_rt.c -o $@

check: $(ELF)
	$(MAKE) -C $(ROOT)/apps/breakout
	$(MAKE) -C $(ROOT)/apps/files
	$(MAKE) -C $(ROOT)/apps/terminal
	cd $(ROOT) && PYTHONPATH=tools uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B apps/desktop/check_arm.py
	cd $(ROOT) && PYTHONPATH=tools uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B apps/desktop/check_battery.py
