NAME = probe
OBJDIR = arm
TWO_STAGE = 0
vpath sc6531e_fm.c ../drivers/media
vpath vita_camera_probe.c ../drivers/media
vpath vita_camera_capture.c ../drivers/media
vpath vita_sensor.c ../drivers/media
vpath %.c ../boot/vita
APP_OBJS1 = arm/app/probe.o arm/app/watchdog.o arm/app/sc6531e_fm.o arm/app/vita_camera_probe.o arm/app/vita_camera_capture.o arm/app/vita_sensor.o
override EXTRA_CFLAGS = -idirafter $(SDK)/newlib
ifeq ($(VITA_V2),1)
override EXTRA_CFLAGS += -DPIOS_NOR_V2
vpath monocypher.c ../crypto
APP_OBJS1 += arm/app/profile.o arm/app/monocypher.o
arm/app/profile.o: profile.inc
arm/app/probe.o: camera.inc
endif
include $(SDK)/build_sc6531.make
APP_CFLAGS += -I. -I.. -I$(SYSDIR) -std=c99
PACK_RELOC = ../build/pack_reloc
LDSCRIPT = ../arch/arm/vita.ld
arm/app/probe.o: ../boot/vita/sfc_poll.h ../boot/vita/board.h
arm/app/sc6531e_fm.o arm/app/probe.o: ../drivers/media/sc6531e_fm.h

arm/app/vita_camera_probe.o arm/app/probe.o: ../drivers/media/vita_camera_probe.h ../drivers/media/vita_sensor.h
arm/app/vita_sensor.o: ../drivers/media/vita_sensor.h

arm/app/vita_camera_probe.o arm/app/vita_camera_capture.o arm/app/probe.o: ../drivers/media/vita_camera_capture.h
