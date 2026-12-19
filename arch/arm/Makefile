NAME = pios
OBJDIR = arm
vpath %.c ../drivers/tty ../drivers/input ../init ../kernel ../mm ../usr ../drivers ../drivers/mmc ../drivers/mtd ../vendor/fatfs ../drivers/bluetooth ../net/bluetooth ../net ../fs ../crypto ../arch/arm
vpath %.s ../arch/arm
TWO_STAGE = 0
APP_OBJS1 = $(addprefix arm/app/,main.o heap.o page.o proc.o pty.o swap.o mmu.o trap.o update.o bluetooth.o channel.o sched.o log.o shell.o time.o block.o bin.o vfs.o fstab.o fd.o copy.o nv.o media.o sd_ro.o ff.o ffunicode.o remote.o queue.o repository.o package.o monocypher.o console.o events.o)
SH_ELF = arm/sh_user.elf
APP_ELF = arm/applets.elf
APP_OBJS1 += arm/app/sh_elf.o arm/app/apps_elf.o
ifeq ($(PAN),1)
include ../net/pan/sources.mk
APP_CFLAGS += -DPIOS_PAN -I../net/pan
vpath %.c ../net/pan
ifeq ($(PAN_TEST),1)
vpath %.c ../tests
APP_OBJS1 += arm/app/pan_loop.o
arm/app/pan_loop.o: APP_CFLAGS += $(PAN_FLAGS)
endif
APP_OBJS1 += arm/app/pan_abi.o $(PAN_OBJS) arm/app/pan.o arm/app/sshd.o arm/app/ip_requests.o
arm/app/pan.o arm/app/sshd.o arm/app/ip_requests.o: APP_CFLAGS += $(PAN_FLAGS)
PAN_OBJS = $(addprefix arm/pan/,$(addsuffix .o,$(PAN_FILES)))
arm/pan/%.o: ../build-pan-src/%.c ../net/pan/user_settings.h ../net/pan/lwipopts.h ../net/pan/btstack_config.h
	@mkdir -p $(@D)
	$(call compile_cc,$(APP_CFLAGS) $(PAN_FLAGS))
.PHONY: pan-objects
pan-objects: $(PAN_OBJS)
endif
include $(SDK)/build_sc6531.make
PACK_RELOC = ./pack_reloc
LDSCRIPT = ../arch/arm/vita.ld
APP_CFLAGS += -DPI_SD_READ_DMA=1 -DPI_SD_WRITE_TRIAL=1 -std=c99 -I.. -I../include -I$(SYSDIR) -I$(SDK)/fpmenu

## The loader copies segments; nmagic removes file padding, not MMU page alignment.
USER_FLAGS = -Os -mthumb -march=armv5te -ffreestanding -nostdlib -fno-pie -fno-stack-protector \
    -fno-asynchronous-unwind-tables -fno-unwind-tables -I../include \
    -Wl,-T,../arch/arm/user.ld -Wl,-e,_start -Wl,--gc-sections -Wl,-n -Wl,--strip-all
arm/app/proc.o arm/app/pty.o: ../drivers/tty/pty.h ../include/pios/termios.h
USER_DEPS = ../include/pios/termios.h ../usr/env.h ../arch/arm/Makefile ../usr/user.h ../usr/user_rt.c ../include/pios/proc.h ../arch/arm/user.ld

$(SH_ELF): ../usr/shell_user.c ../usr/line_edit.h ../usr/cli.h ../usr/env.h $(USER_DEPS) | objdir
	$(CC) $(USER_FLAGS) $< ../usr/user_rt.c -o $@

$(APP_ELF): ../usr/applets.c ../usr/filters.h ../usr/monitor.h ../usr/pkg_cli.h ../usr/file_cli.h ../usr/applet_help.h ../usr/cli.h ../include/pios/applets.def $(USER_DEPS) | objdir
	$(CC) $(USER_FLAGS) $< ../usr/user_rt.c -o $@

arm/app/sh_elf.o: $(SH_ELF) ../tools/embed.py | objdir
	python3 ../tools/embed.py $(SH_ELF) arm/sh_elf.c sh_elf --elf
	$(CC) $(CFLAGS) $(APP_CFLAGS) -c arm/sh_elf.c -o $@

arm/app/apps_elf.o: $(APP_ELF) ../tools/embed.py | objdir
	python3 ../tools/embed.py $(APP_ELF) arm/apps_elf.c apps_elf --elf
	$(CC) $(CFLAGS) $(APP_CFLAGS) -c arm/apps_elf.c -o $@

arm/app/bin.o arm/app/shell.o: ../include/pios/applets.def

arm/app/console.o: ../drivers/video/fb.h ../include/pios/display.h ../include/pios/proc.h
arm/app/fd.o: ../include/pios/display.h ../include/pios/proc.h

arm/app/console.o arm/app/fd.o arm/app/events.o: ../include/pios/input.h
$(filter-out arm/app/apps_elf.o arm/app/sh_elf.o,$(APP_OBJS1)): ../include/pios/proc.h

ifeq ($(PAN_TEST),1)
APP_CFLAGS += -DPAN_TEST
LFLAGS += -Wl,-u,loop_start,-u,loop_io
endif
