OUT := ../../build/cm4-net
CC := clang --target=arm-none-eabi -mthumb -Oz -ffreestanding -fno-builtin -nostdlib \
      -fno-unwind-tables -fno-asynchronous-unwind-tables -Wall -Wextra -Werror -fuse-ld=lld
ROM ?= $(HOME)/Documentos/vita/firmware/bluetooth/cm4.rom.bin
.DELETE_ON_ERROR:

.PHONY: check
check: $(OUT)/cm4.bin $(OUT)/host.bin
	uv run --no-project --with unicorn python -B replay.py $(OUT) "$(ROM)"

$(OUT):
	mkdir -p $@

$(OUT)/cm4.elf: idle.S bnep.c page.h Makefile | $(OUT)
	$(CC) -mcpu=cortex-m4 -mfloat-abi=soft -Wl,-Ttext=0x11000000,-e,idle idle.S bnep.c -o $@

$(OUT)/host.elf: host.c bnep.c page.h Makefile | $(OUT)
	$(CC) -mcpu=arm926ej-s -DHOST_REFERENCE -Wl,-Ttext=0x14000000,-e,submit host.c bnep.c -o $@

$(OUT)/%.bin: $(OUT)/%.elf
	llvm-objcopy -O binary -j .text $< $@
