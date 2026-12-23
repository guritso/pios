ROOT := ../..
ELF := $(ROOT)/build/files.elf
ARM := clang --target=arm-none-eabi -fuse-ld=lld
FLAGS := -Os -mthumb -march=armv5te -ffreestanding -nostdlib -fno-pie -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -ffunction-sections -fdata-sections -Wall -Wextra -Werror -I$(ROOT)/include -I$(ROOT)/usr
LDFLAGS := -Wl,-T,$(ROOT)/arch/arm/user.ld -Wl,-e,_start -Wl,--gc-sections -Wl,-z,max-page-size=4096 -Wl,--strip-all

.PHONY: all check
all: $(ELF)
$(ELF): files.c $(ROOT)/drivers/video/font.h $(ROOT)/usr/user_rt.c $(ROOT)/usr/user.h $(ROOT)/usr/graphics.h $(ROOT)/include/pios/input.h $(ROOT)/include/pios/bin.h
	mkdir -p $(@D)
	$(ARM) $(FLAGS) $(LDFLAGS) files.c $(ROOT)/usr/user_rt.c -o $@

check: $(ELF)
	cd $(ROOT) && PYTHONPATH=tools uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B apps/files/check_arm.py
