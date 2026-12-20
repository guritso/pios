# Standalone ELF. Nothing in the kernel build depends on this directory.
ROOT := ../..
ELF := $(ROOT)/build/breakout.elf
.PHONY: all publish
all: $(ELF)

$(ROOT)/build/%.elf: %.c game.h stages.h $(ROOT)/usr/graphics.h $(ROOT)/usr/env.h $(ROOT)/include/pios/display.h $(ROOT)/include/pios/input.h $(ROOT)/include/pios/keys.h $(ROOT)/usr/cli.h $(ROOT)/include/pios/bin.h $(ROOT)/usr/user.h $(ROOT)/usr/user_rt.c $(ROOT)/include/pios/proc.h $(ROOT)/arch/arm/user.ld
	mkdir -p $(ROOT)/build
	clang --target=arm-none-eabi -fuse-ld=lld -Os -mthumb -march=armv5te -ffreestanding -nostdlib -fno-pie -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -Wall -Wextra -Werror -I$(ROOT)/include -I$(ROOT)/usr -Wl,-T,$(ROOT)/arch/arm/user.ld -Wl,-e,_start -Wl,--gc-sections -Wl,-z,max-page-size=4096 -Wl,--strip-all $< $(ROOT)/usr/user_rt.c -o $@

publish: $(ELF)
	cd $(ROOT) && PYTHONPATH=tools python3 -B apps/breakout/publish.py

.PHONY: check
$(ROOT)/build/breakout-game-test: game_test.c game.h stages.h | $(ELF)
	$(CC) -std=c11 -Wall -Wextra -Werror -O2 $< -o $@

check: $(ELF) $(ROOT)/build/breakout-game-test
	$(ROOT)/build/breakout-game-test
	cd $(ROOT) && PYTHONPATH=tools uv run --no-project --with unicorn --with pynacl python -B apps/breakout/check.py

.PHONY: check-timing
# Set PIOS_PREVIOUS_KERNEL to the flat production kernel artifact before
# the immediate-present ABI, and optionally PIOS_CURRENT_KERNEL to the new one.
check-timing: $(ELF) $(ROOT)/build/breakout-game-test
	$(ROOT)/build/breakout-game-test
	cd $(ROOT) && PYTHONPATH=tools uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B apps/breakout/check_timing.py
