NAME = probe
OBJDIR = arm
TWO_STAGE = 0
vpath %.c ../boot/vita
APP_OBJS1 = arm/app/probe.o arm/app/watchdog.o
override EXTRA_CFLAGS = -idirafter $(SDK)/newlib
include $(SDK)/build_sc6531.make
APP_CFLAGS += -I.. -I$(SYSDIR) -std=c99
PACK_RELOC = ../build/pack_reloc
LDSCRIPT = ../arch/arm/vita.ld
arm/app/probe.o: ../boot/vita/sfc_poll.h ../boot/vita/board.h
