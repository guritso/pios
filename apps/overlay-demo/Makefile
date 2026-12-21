ROOT := ../..
ELF := $(ROOT)/build/overlay-demo.elf
PROBE := $(ROOT)/build/overlay-probe.elf
ARM := clang --target=arm-none-eabi -fuse-ld=lld
FLAGS := -Os -mthumb -march=armv5te -ffreestanding -nostdlib -fno-pie -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -Wall -Wextra -Werror -I$(ROOT)/include -I$(ROOT)/usr
LDFLAGS := -Wl,-T,$(ROOT)/arch/arm/user.ld -Wl,-e,_start -Wl,--gc-sections -Wl,-z,max-page-size=4096 -Wl,--strip-all
DEPS := $(ROOT)/include/pios/bin.h $(ROOT)/include/pios/overlay.h $(ROOT)/include/pios/proc.h $(ROOT)/usr/cli.h $(ROOT)/usr/env.h $(ROOT)/usr/user.h $(ROOT)/usr/user_rt.c $(ROOT)/arch/arm/user.ld

.PHONY: all check
all: $(ELF)

$(ELF): demo.c $(DEPS)
	mkdir -p $(@D)
	$(ARM) $(FLAGS) $(LDFLAGS) $< $(ROOT)/usr/user_rt.c -o $@

$(PROBE): $(ROOT)/tests/overlay_app.c $(DEPS) $(ROOT)/include/pios/display.h
	mkdir -p $(@D)
	$(ARM) $(FLAGS) $(LDFLAGS) $< $(ROOT)/usr/user_rt.c -o $@

check: $(ELF) $(PROBE)
	cd $(ROOT) && PIOS_OVERLAY_DEMO=$(abspath $(ELF)) PIOS_OVERLAY_PROBE=$(abspath $(PROBE)) PYTHONPATH=tools uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B tests/overlay.py
