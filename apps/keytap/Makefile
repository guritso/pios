ROOT := ../..
OUT := $(ROOT)/build/keytap.elf
.PHONY: all check
all: $(OUT)
$(OUT): keytap.c $(ROOT)/usr/user.h $(ROOT)/usr/user_rt.c $(ROOT)/include/pios/input.h $(ROOT)/include/pios/keys.h $(ROOT)/include/pios/bin.h $(ROOT)/arch/arm/user.ld
	mkdir -p $(@D)
	clang --target=arm-none-eabi -fuse-ld=lld -Os -mthumb -march=armv5te -ffreestanding -nostdlib -fno-pie -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -Wall -Wextra -Werror -I$(ROOT)/include -I$(ROOT)/usr -Wl,-T,$(ROOT)/arch/arm/user.ld -Wl,-e,_start -Wl,--gc-sections -Wl,-z,max-page-size=4096 -Wl,--strip-all $< $(ROOT)/usr/user_rt.c -o $@
check: $(OUT)
	$(MAKE) -C $(ROOT) check-uinput
