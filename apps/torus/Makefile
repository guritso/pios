ROOT := ../..
OUT := $(ROOT)/build/torus
ELF := $(ROOT)/build/torus.elf
CC_ARM := clang --target=arm-none-eabi -march=armv5te
BASE := -Os -std=c11 -Wall -Wextra -Werror -ffreestanding -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -DTORUS_PACKAGE -I. -I$(ROOT)/include -I$(ROOT)/usr
.PHONY: all check
all: $(ELF)
$(OUT):
	mkdir -p $@
$(OUT)/renderer.o: renderer.c render.h $(wildcard sdk/*.h) Makefile | $(OUT)
	$(CC_ARM) $(BASE) -marm -DTORUS_FAST_BUILD -fno-jump-tables -fPIC -fvisibility=hidden -c $< -o $@
$(OUT)/torus.o: torus.c render.h $(wildcard sdk/*.h) $(ROOT)/include/pios/input.h $(ROOT)/include/pios/display.h $(ROOT)/include/pios/proc.h $(ROOT)/usr/graphics.h $(ROOT)/usr/cli.h $(ROOT)/usr/user.h $(ROOT)/vendor/fpdoom/fpmenu/font8x16.h Makefile | $(OUT)
	$(CC_ARM) $(BASE) -mthumb -fno-pie -I$(ROOT)/vendor/fpdoom/fpmenu -c $< -o $@
$(ELF): $(OUT)/torus.o $(OUT)/renderer.o $(ROOT)/usr/user_rt.c user.ld Makefile
	$(CC_ARM) $(BASE) -mthumb -fno-pie -nostdlib -fuse-ld=lld -Wl,-T,user.ld,-z,max-page-size=4096,--gc-sections,--strip-all,-Map,$(OUT)/torus.map $(OUT)/torus.o $(OUT)/renderer.o $(ROOT)/usr/user_rt.c -o $@
check: $(ELF)
	cd $(ROOT) && PYTHONPATH=tools uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B apps/torus/check.py
