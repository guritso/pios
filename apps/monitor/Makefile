ROOT := ../..
ELF := $(ROOT)/build/monitor.elf
ARM := clang --target=arm-none-eabi -fuse-ld=lld
FLAGS := -Os -mthumb -march=armv5te -ffreestanding -nostdlib -fno-pie -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -ffunction-sections -fdata-sections -Wall -Wextra -Werror -I$(ROOT)/include -I$(ROOT)/usr
LDFLAGS := -Wl,-T,$(ROOT)/arch/arm/user.ld -Wl,-e,_start -Wl,--gc-sections -Wl,-z,max-page-size=4096 -Wl,--strip-all

.PHONY: all check
all: $(ELF)
$(ELF): monitor.c rows.h $(ROOT)/drivers/video/font.h $(ROOT)/usr/user_rt.c $(ROOT)/usr/user.h $(ROOT)/usr/graphics.h $(ROOT)/include/pios/input.h $(ROOT)/include/pios/bin.h
	mkdir -p $(@D)
	$(ARM) $(FLAGS) $(LDFLAGS) monitor.c $(ROOT)/usr/user_rt.c -o $@

check: $(ELF)
	$(CC) -std=c11 -Wall -Wextra -Werror -I$(ROOT)/include rows_test.c -o $(ROOT)/build/monitor-rows-test
	$(ROOT)/build/monitor-rows-test
	cd $(ROOT) && PYTHONPATH=tools uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B apps/monitor/check_arm.py
