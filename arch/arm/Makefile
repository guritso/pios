NAME = pios
OBJDIR = arm
vpath %.c ../drivers/tty ../drivers/input ../init ../kernel ../mm ../usr ../drivers ../drivers/mmc ../drivers/mtd ../vendor/fatfs ../drivers/bluetooth ../net/bluetooth ../net ../fs ../crypto ../arch/arm
vpath %.s ../arch/arm
vpath charger.c ../drivers/power
vpath battery.c ../drivers/power
vpath vibrator.c ../drivers/power
vpath windows.c ../drivers/video
vpath %.c ../drivers/sim
vpath idle.c ../drivers/video
TWO_STAGE = 0
ifneq ($(PAN),1)
LEGACY_CHANNEL = channel.o
LEGACY_REMOTE = remote.o
endif
APP_OBJS1 = $(addprefix arm/app/,main.o heap.o page.o oom_kill.o proc.o proc_status.o restrict.o cred.o permission.o pty.o swap.o mmu.o trap.o update.o bluetooth.o $(LEGACY_CHANNEL) sched.o log.o shell.o time.o block.o sysconfig.o bin.o vfs.o fstab.o fd.o copy.o nv.o media.o sd_ro.o ff.o ffunicode.o $(LEGACY_REMOTE) queue.o repository.o package.o monocypher.o console.o events.o)
arm/app/sysconfig.o arm/app/main.o arm/app/pan.o arm/app/https.o arm/app/remote.o arm/app/server.o: ../include/pios/sysconfig.h ../include/pios/sysconfig.def
SH_ELF = arm/sh_user.elf
APP_OBJS1 += arm/app/battery.o arm/app/charger.o arm/app/vibrator.o
arm/app/vibrator.o arm/app/main.o arm/app/sched.o arm/app/proc.o: ../drivers/power/vibrator.h ../include/pios/vibrator.h
APP_OBJS1 += arm/app/sim_engine.o arm/app/sc6531e_sim.o
arm/app/sim_engine.o arm/app/sc6531e_sim.o: ../drivers/sim/sim_engine.h ../include/pios/sim.h
arm/app/proc.o arm/app/sched.o: ../include/pios/sim.h
APP_OBJS1 += arm/app/keylight.o
arm/app/keylight.o arm/app/block.o: ../include/pios/storage.h
APP_OBJS1 += arm/app/windows.o arm/app/idle.o
arm/app/idle.o arm/app/console.o arm/app/proc.o: ../drivers/video/idle.h ../include/pios/light.h ../include/pios/display.h
arm/app/windows.o arm/app/fd.o arm/app/proc.o arm/app/console.o arm/app/events.o: ../include/pios/wm.h ../drivers/video/windows.h ../include/pios/display.h
APP_ELF = arm/applets.elf
arm/app/keylight.o arm/app/proc.o $(APP_ELF): ../include/pios/light.h
arm/app/keylight.o arm/app/proc.o arm/app/console.o arm/app/main.o: ../drivers/input/keylight.h
APP_OBJS1 += arm/app/sh_elf.o arm/app/apps_elf.o
ifeq ($(PAN),1)
vpath charger_trim.c ../drivers/power
APP_OBJS1 += arm/app/charger_trim.o
arm/app/main.o arm/app/charger_trim.o: ../include/pios/charger.h
include ../net/pan/sources.mk
APP_CFLAGS += -DPIOS_PAN -I../net/pan
vpath %.c ../net/pan ../net/ssh ../drivers/audio ../drivers/media
APP_OBJS1 += arm/app/radio.o arm/app/sc6531e_fm.o arm/app/video.o
arm/app/video.o arm/app/fd.o arm/app/proc.o arm/app/sched.o arm/app/main.o: ../include/pios/video.h
arm/app/radio.o arm/app/sc6531e_fm.o: ../drivers/media/sc6531e_fm.h
arm/app/radio.o arm/app/sc6531e_fm.o arm/app/fd.o arm/app/proc.o arm/app/pan.o: ../drivers/media/radio.h ../include/pios/radio.h
ifeq ($(PAN_TEST),1)
vpath %.c ../tests
APP_OBJS1 += arm/app/pan_loop.o
arm/app/pan_loop.o: APP_CFLAGS += $(PAN_FLAGS)
endif
APP_OBJS1 += arm/app/service.o arm/app/pan_abi.o $(PAN_OBJS) arm/app/pan.o arm/app/config.o arm/app/server.o arm/app/sftp_fs.o arm/app/ip_requests.o arm/app/pan_repo.o arm/app/https.o
APP_OBJS1 += arm/app/a2dp_audio.o arm/app/audio.o arm/app/local_audio.o arm/app/mic.o
arm/app/audio.o arm/app/local_audio.o arm/app/mic.o: ../drivers/audio/local_audio.h ../include/pios/audio.h ../include/pios/mic.h
arm/app/mic.o arm/app/local_audio.o: ../drivers/audio/mic_hw_api.h
arm/app/local_audio.o: ../drivers/audio/mic_hw.h
arm/app/fd.o arm/app/proc.o arm/app/sched.o arm/app/main.o: ../include/pios/mic.h
arm/app/audio.o: ../net/pan/a2dp_audio.h
arm/app/local_audio.o: ../include/pios/memory.h ../drivers/audio/sc6531e.h ../drivers/audio/boot_pmu_stock.h ../drivers/mtd/flash_ro.h ../drivers/mtd/nv.h
arm/app/console.o arm/app/main.o arm/app/sched.o: ../include/pios/audio.h
arm/app/a2dp_audio.o: APP_CFLAGS += $(PAN_FLAGS)
arm/app/a2dp_audio.o arm/app/pan.o: ../net/pan/a2dp_audio.h ../include/pios/audio.h
arm/app/fd.o arm/app/proc.o: ../include/pios/audio.h
arm/app/pan.o: ../net/pan/fallback.h ../net/pan/bonds.h ../net/pan/radio.h ../net/pan/mail_irq.h ../drivers/bluetooth/mailbox.h ../net/pan/rx.h ../net/pan/tx.h
arm/app/pan.o arm/app/config.o arm/app/server.o arm/app/sftp_fs.o arm/app/ip_requests.o arm/app/pan_repo.o arm/app/https.o: APP_CFLAGS += $(PAN_FLAGS)
arm/app/https.o arm/app/ip_requests.o arm/app/server.o: ../net/pan/https.h
arm/app/ip_requests.o: ../net/pan/https_http.h
PAN_OBJS = $(addprefix arm/pan/,$(addsuffix .o,$(PAN_FILES)))
# Keep service slice boundaries at actual object-file edges. LTO would
# merge wolfCrypt into unrelated sections and could inline a shared callback.
$(filter arm/pan/wolfssl/wolfcrypt/src/%,$(PAN_OBJS)): APP_CFLAGS += -fno-lto
# Optimize arithmetic and certificate processing on the ARM9 without
# changing library verification policy or the service slice boundaries.
$(filter arm/pan/wolfssl/wolfcrypt/src/%,$(PAN_OBJS)): APP_CFLAGS += -O2
SSH_PORT_OBJS = arm/app/server.o arm/app/sftp_fs.o $(filter arm/pan/wolfssh/%,$(PAN_OBJS))
$(SSH_PORT_OBJS): APP_CFLAGS += -I../net/ssh -include ../net/ssh/wolfssh_port.h
$(SSH_PORT_OBJS): ../net/ssh/wolfssh_port.h ../net/ssh/myFilesystem.h
arm/app/sftp_fs.o arm/pan/wolfssh/src/wolfsftp.o: APP_CFLAGS += -DPIOS_SFTP_ERRNO
cm4.stamp: ../net/cm4/build.sh $(wildcard ../net/cm4/*.[chS]) ../net/cm4/worker.ld
	bash ../net/cm4/build.sh
arm/app/bluetooth.o: cm4.stamp
arm/app/bluetooth.o: APP_CFLAGS += -I.
arm/app/pan.o: ../net/pan/control.inc ../net/pan/rpc.inc ../net/pan/sum.inc
arm/pan/lwip/src/core/tcp_in.o: APP_CFLAGS += -include ../net/pan/tcp_rx.h
arm/pan/lwip/src/core/tcp_in.o: ../net/pan/tcp_rx.h
cm4_bnep.c: ../net/cm4/bnep.py ../build-pan-src/btstack/src/classic/bnep.c
	python3 ../net/cm4/bnep.py
arm/pan/btstack/src/classic/bnep.o: APP_CFLAGS += -I../build-pan-src/btstack/src/classic
arm/pan/btstack/src/classic/bnep.o: cm4_bnep.c ../net/pan/bnep_apply.inc
	@mkdir -p $(@D)
	$(call compile_cc,$(APP_CFLAGS) $(PAN_FLAGS))
arm/pan/%.o: ../build-pan-src/%.c ../net/pan/user_settings.h ../net/pan/lwipopts.h ../net/pan/btstack_config.h
	@mkdir -p $(@D)
	$(call compile_cc,$(APP_CFLAGS) $(PAN_FLAGS))
.PHONY: pan-objects
pan-objects: $(PAN_OBJS)
endif
vpath rtc.c ../drivers/rtc
APP_OBJS1 += arm/app/rtc.o
arm/app/rtc.o arm/app/time.o arm/app/proc.o: ../drivers/rtc/rtc.h ../include/pios/clock.h
ifeq ($(VITA_V2),1)
vpath profile.c ../boot/vita
override EXTRA_CFLAGS += -DPIOS_NOR_V2
APP_OBJS1 += arm/app/profile.o
arm/app/profile.o: APP_CFLAGS += -I.
arm/app/profile.o: profile.inc
ifeq ($(PAN),1)
APP_OBJS1 += arm/app/vita_camera_probe.o arm/app/vita_camera_capture.o arm/app/vita_sensor.o
arm/app/video.o: APP_CFLAGS += -I.
arm/app/video.o: camera.inc
arm/app/video.o arm/app/vita_camera_probe.o arm/app/vita_camera_capture.o: ../drivers/media/vita_camera_probe.h ../drivers/media/vita_camera_capture.h ../drivers/media/video_stream.h ../drivers/media/video_preview.h ../drivers/media/video_retry.h
arm/app/vita_sensor.o: ../drivers/media/vita_sensor.h
endif
endif
ifeq ($(VITA_NOR),1)
vpath %.c ../boot/vita
vpath ab.c ../boot
APP_OBJS1 += arm/app/ab.o arm/app/sd_update.o arm/app/live.o
arm/app/live.o arm/app/proc.o: ../include/pios/release.h
arm/app/live.o arm/app/ab.o arm/app/sd_update.o: ../include/pios/bootctl.h  ../boot/ab.h ../boot/vita/board.h
vpath %.s ../boot/vita
CFLAGS_NOR = -DPIOS_NOR_BOOT
APP_OBJS1 += arm/app/crash.o arm/app/kmsg.o
arm/app/kmsg.o: ../include/pios/release.h
arm/app/main.o arm/app/crash.o arm/app/kmsg.o arm/app/log.o arm/app/sched.o arm/app/proc.o arm/app/block.o: ../include/pios/crash.h
arm/app/log.o: ../boot/vita/board.h
arm/app/console.o: ../drivers/video/boot.h ../drivers/video/boot-logo.h ../drivers/video/boot-logo-render.h
arm/app/main.o arm/sys/syscode.o: ../boot/vita/splash.h
arm/sys/syscode.o: ../vendor/fpdoom/fpdoom/lcd_vita_iv.h
override EXTRA_CFLAGS += $(CFLAGS_NOR)
APP_OBJS1 += arm/app/nor.o arm/app/health.o arm/app/confirm.o arm/app/watchdog.o arm/board_data.o
arm/app/nor.o: ../boot/vita/sfc_command.h ../boot/vita/sfc_poll.h ../boot/vita/sr_volatile.h $(SYSDIR)/sfc.h
arm/app/nor.o arm/app/watchdog.o arm/app/health.o: ../boot/vita/board.h
arm/board_data.o: board_data.c | objdir
	$(CC) $(CFLAGS) $(APP_CFLAGS) -c $< -o $@
endif
ifeq ($(VITA_PROBE),1)
vpath probe.c ../boot/vita
ifeq ($(SECTOR_TRIAL),1)
vpath sector_trial.c ../boot/vita
vpath sector_mask.s ../boot/vita
arm/app/probe.o: APP_CFLAGS += -DPIOS_SECTOR_TRIAL
APP_OBJS1 += arm/app/sector_trial.o arm/app/sector_mask.o
arm/app/sector_trial.o: ../boot/vita/sfc_command.h ../boot/vita/sfc_poll.h ../boot/vita/board.h
endif
ifeq ($(SR_TRIAL),1)
vpath sr_trial.c ../boot/vita
ifeq ($(SR_SECTOR_TEST),1)
arm/app/sr_trial.o: APP_CFLAGS += -DPIOS_SR_SECTOR_TEST
endif
arm/app/probe.o: APP_CFLAGS += -DPIOS_SR_TRIAL
APP_OBJS1 += arm/app/sr_trial.o
arm/app/sr_trial.o: ../boot/vita/sfc_poll.h ../boot/vita/sr_volatile.h ../boot/vita/board.h
endif
override EXTRA_CFLAGS += -DPIOS_NOR_DIAGNOSTIC
APP_OBJS1 += arm/app/probe.o
arm/app/probe.o: ../boot/vita/sfc_poll.h ../boot/vita/board.h
endif
include $(SDK)/build_sc6531.make
PACK_RELOC = ./pack_reloc
LDSCRIPT = ../arch/arm/vita.ld
APP_CFLAGS += -DPI_SD_READ_DMA=1 -DPI_SD_WRITE_TRIAL=1 -std=c99 -I.. -I../include -I$(SYSDIR) -I$(SDK)/fpmenu

## The loader copies segments; nmagic removes file padding, not MMU page alignment.
# The recovery shell and multicall binary are resident bytes in every NOR
# slot. Optimize only these two accepted user programs, not the kernel,
# external packages, signing paths or the board data.
BUILTIN_OPT = $(if $(filter clang,$(COMPILER)),-Oz -DPIOS_BUILTIN_ELF,-Os)
# The Thumb SVC ABI uses r7 for syscall numbers. Keep it free on Clang
# targets that otherwise reserve it as the frame pointer.
USER_FLAGS = $(if $(filter 1,$(PAN)),-DPIOS_PAN) $(BUILTIN_OPT) -mthumb -fomit-frame-pointer -march=armv5te -ffreestanding -nostdlib -fno-pie -fno-stack-protector \
    -fno-asynchronous-unwind-tables -fno-unwind-tables -I../include \
    -Wl,-T,../arch/arm/user.ld -Wl,-e,_start -Wl,--gc-sections -Wl,-n -Wl,--strip-all
arm/app/proc.o arm/app/pty.o: ../drivers/tty/pty.h ../include/pios/termios.h
arm/app/proc.o: ../include/pios/account.h
USER_DEPS = ../include/pios/account.h ../include/pios/bootctl.h ../include/pios/termios.h ../include/pios/tty.h ../usr/env.h ../arch/arm/Makefile ../usr/user.h ../usr/user_rt.c ../include/pios/proc.h ../arch/arm/user.ld

$(SH_ELF): ../usr/shell_user.c ../usr/line_edit.h ../usr/sh_history.h ../usr/cli.h ../usr/env.h ../include/pios/keymap.h ../include/pios/multitap.h ../include/pios/keys.h $(USER_DEPS) | objdir
	$(CC) $(USER_FLAGS) $< ../usr/user_rt.c -o $@

$(APP_ELF): ../usr/applets.c ../include/pios/sim.h ../usr/service_user.h ../usr/dirs.h ../include/pios/service.h ../usr/date_cli.h ../include/pios/clock.h ../include/pios/display.h ../usr/filters.h ../usr/monitor.h ../usr/pkg_cli.h ../include/pios/release.h ../usr/file_cli.h ../usr/applet_help.h ../usr/cli.h ../include/pios/applets.def $(USER_DEPS) | objdir
	$(CC) $(USER_FLAGS) $(if $(filter 1,$(VITA_NOR)),-DPIOS_NOR_BOOT) $< ../usr/user_rt.c -o $@

arm/app/sh_elf.o: $(SH_ELF) ../tools/embed.py | objdir
	python3 ../tools/embed.py $(SH_ELF) arm/sh_elf.c sh_elf --elf
	$(CC) $(CFLAGS) $(APP_CFLAGS) -c arm/sh_elf.c -o $@

arm/app/apps_elf.o: $(APP_ELF) ../tools/embed.py | objdir
	python3 ../tools/embed.py $(APP_ELF) arm/apps_elf.c apps_elf --elf
	$(CC) $(CFLAGS) $(APP_CFLAGS) -c arm/apps_elf.c -o $@

arm/app/bin.o arm/app/shell.o: ../include/pios/applets.def
arm/app/bin.o: ../include/pios/coreutils.def ../include/pios/pkg_version.h
$(APP_ELF): ../include/pios/pkg_version.h
arm/app/repository.o: ../include/pios/repo.h
$(APP_ELF) arm/app/pan_repo.o: ../include/pios/pkg_config.h
$(APP_ELF): ../usr/pkg_config_user.h

arm/app/console.o: ../drivers/video/damage.h ../drivers/video/scanout.h ../drivers/video/rotate.h ../drivers/video/fb.h ../drivers/video/lcd.h ../drivers/video/metrics.h ../drivers/video/overlay.h ../include/pios/overlay.h ../drivers/video/display.h ../include/pios/display.h ../include/pios/proc.h $(SYSDIR)/syscode.h
arm/app/proc.o: ../include/pios/display.h ../include/pios/overlay.h ../include/pios/input.h
arm/app/fd.o: ../include/pios/display.h ../include/pios/overlay.h ../include/pios/proc.h ../include/pios/battery.h
arm/app/proc.o arm/app/sched.o: ../include/pios/battery.h
arm/app/charger.o arm/app/battery.o: ../drivers/power/charger.h ../drivers/power/battery_internal.h
arm/app/charger.o arm/app/fd.o arm/app/shell.o: ../include/pios/charger.h
arm/app/battery.o: ../drivers/power/gauge.h ../include/pios/battery.h ../drivers/power/battery_internal.h ../drivers/mtd/flash_ro.h

arm/app/console.o arm/app/fd.o arm/app/events.o: ../include/pios/input.h
arm/app/console.o arm/app/fd.o: ../include/pios/console_actions.h
$(filter-out arm/app/apps_elf.o arm/app/sh_elf.o,$(APP_OBJS1)): ../include/pios/proc.h
$(filter-out arm/app/apps_elf.o arm/app/sh_elf.o,$(APP_OBJS1)): ../include/pios/tty.h

ifeq ($(PAN),0)
# Unicorn calls the allocator directly by symbol, outside the LTO call graph.
LFLAGS += -Wl,-u,malloc,-u,calloc,-u,realloc,-u,free
endif

ifeq ($(PAN_TEST),1)
APP_CFLAGS += -DPAN_TEST
LFLAGS += -Wl,-u,loop_start,-u,loop_io
endif

# The optional factory profile is specific to the board being provisioned.
.PHONY: force-battery-profile
arm/app/battery.o: force-battery-profile
ifneq ($(BATTERY_PROFILE),)
arm/app/battery.o: APP_CFLAGS += -DPIOS_BATTERY_PROFILE -include $(abspath $(BATTERY_PROFILE))
endif

arm/app/sd_update.o: ../boot/vita/sd_claim.h
