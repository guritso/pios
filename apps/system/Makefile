ROOT := ../..
BUILD ?= $(ROOT)/build
ELF := $(BUILD)/system.elf
ARM := clang --target=arm-none-eabi -fuse-ld=lld
FLAGS := -Os -mthumb -march=armv5te -ffreestanding -nostdlib -fno-pie -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -ffunction-sections -fdata-sections -Wall -Wextra -Werror -I$(ROOT)/include -I$(ROOT)/usr -I$(BUILD)
LDFLAGS := -Wl,-T,$(ROOT)/arch/arm/user.ld -Wl,-e,_start -Wl,--gc-sections -Wl,-z,max-page-size=4096 -Wl,--strip-all

.PHONY: all check
all: $(ELF)
$(BUILD)/system-small-font.h: small_font.py $(ROOT)/drivers/video/font.h
	mkdir -p $(@D)
	python3 $^ > $@.tmp && mv $@.tmp $@
$(ELF): system.c $(BUILD)/system-small-font.h $(ROOT)/drivers/video/font.h $(ROOT)/usr/user_rt.c $(ROOT)/usr/user.h $(ROOT)/usr/graphics.h $(ROOT)/include/pios/input.h $(ROOT)/include/pios/bin.h $(ROOT)/include/pios/light.h $(ROOT)/include/pios/clock.h $(ROOT)/include/pios/service.h
	mkdir -p $(@D)
	$(ARM) $(FLAGS) $(LDFLAGS) system.c $(ROOT)/usr/user_rt.c -o $@

check: $(ELF)
	cd $(ROOT) && PIOS_SYSTEM_BUILD=$(abspath $(BUILD)) PYTHONPATH=tools uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B apps/system/check_arm.py
