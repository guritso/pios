# Standalone native PiOS package; the course atlas is streamed, not PT_LOAD.
ROOT := ../..
OUT := $(ROOT)/build/slalom
SRC := $(CURDIR)
.PHONY: all check
all: $(OUT)/slalom.elf

$(OUT):
	mkdir -p $@

$(OUT)/inv.h: atlas.py | $(OUT)
	python3 atlas.py reciprocal $@

$(OUT)/engine.elf: slalom.c arithmetic.S render.h atlas.h $(OUT)/inv.h $(ROOT)/usr/user.h $(ROOT)/usr/user_rt.c $(ROOT)/usr/graphics.h $(ROOT)/arch/arm/user.ld | $(OUT)
	clang --target=arm-none-eabi -fuse-ld=lld -Os -mthumb -march=armv5te -ffreestanding -nostdlib -fno-pie -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -Wall -Wextra -Werror -I$(OUT) -I$(ROOT)/include -I$(ROOT)/usr -Wl,-T,$(ROOT)/arch/arm/user.ld -Wl,-e,_start -Wl,--gc-sections -Wl,-z,max-page-size=4096 -Wl,--strip-all $< arithmetic.S $(ROOT)/usr/user_rt.c -o $@

$(OUT)/slalom.elf: $(OUT)/engine.elf atlas.py
	python3 atlas.py pack $< $@

check: all
	python3 atlas.py check $(OUT)/slalom.elf
	$(CC) -std=c11 -g -O2 -I$(OUT) -Wall -Wextra -Werror -fsanitize=address,undefined check_native.c -o $(OUT)/check-native
	$(OUT)/check-native $(OUT)/slalom.elf
	cd $(ROOT) && PYTHONPATH=tools uv run --no-project --with unicorn --with pynacl python -B apps/slalom/check_arm.py
