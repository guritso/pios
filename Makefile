BIN ?= $(HOME)/VITA-IV/projetos/02-monitor-pc/bin
PIOS_APPS ?= $(abspath ../pios-repository/apps)
APP_FIXTURE = PIOS_SDK="$(CURDIR)" BUILD="$(abspath build)"
FPHELPER ?= $(HOME)/.local/libexec/pi-os/fphelper
PY = uv run --no-project --with unicorn --with pynacl python -B
LEGACY_PY = PIOS_ARM_BUILD=build-legacy $(PY)
CORE = mm/heap.c mm/page.c kernel/sched.c kernel/log.c kernel/swap.c usr/shell.c fs/time.c fs/block.c fs/bin.c fs/vfs.c fs/fstab.c fs/copy.c drivers/mtd/nv.c tools/media.c vendor/fatfs/ff.c vendor/fatfs/ffunicode.c net/remote.c net/queue.c net/repository.c net/package.c crypto/monocypher.c
FLAGS = -I. -Iinclude -std=c11 -Wall -Wextra -Werror -O2
CORE += drivers/power/charger.c drivers/power/battery.c drivers/power/vibrator.c
.PHONY: all arm legacy-arm check check-proc boot verify clean
all: arm
build:
	mkdir -p build
build/pack_reloc: vendor/fpdoom/pack_reloc/pack_reloc.c | build
	cc -O2 $< -o $@
arm: pan-deps build/pack_reloc
	$(MAKE) -C build $(ARM_FLAGS) PAN=1 all
	python3 tools/check_ram.py build/pios.bin build/arm/pios.elf
	llvm-size build/arm/pios.elf
.PHONY: check-cm4
ROM ?= $(HOME)/Documentos/vita/firmware/bluetooth/cm4.rom.bin
check-cm4: arm
	$(PY) tests/bt_ahb_b4.py
	$(PY) tests/pan_irq.py build
	$(MAKE) -C tests/cm4 ../../build/cm4-net/host.bin ../../build/cm4-net/cm4.bin
	uv run --no-project --with unicorn python -B tests/cm4/dual.py build/cm4-net "$(ROM)"

legacy-arm: build/pack_reloc
	install -D build/pack_reloc build-legacy/pack_reloc
	$(MAKE) -C build-legacy $(ARM_FLAGS) PAN=0 all
	python3 tools/check_ram.py build-legacy/pios.bin build-legacy/arm/pios.elf
build-legacy/arm/sh_elf.c build-legacy/arm/apps_elf.c: | legacy-arm
	@test -s $@
build/pios: include/pios/pkg_version.h fs/tmp_audit.inc fs/tmp_reaper.inc build-legacy/arm/sh_elf.c build-legacy/arm/apps_elf.c usr/applet_help.h include/pios/applets.def $(CORE) tools/sim.c include/pios.h include/pios/bin.h include/pios/net.h include/pios/pkg.h include/pios/storage.h include/pios/layout.h include/pios/proc.h vendor/fatfs/ffconf.h | build
	clang $(FLAGS) -ffunction-sections -Wl,--gc-sections $(CORE) build-legacy/arm/sh_elf.c build-legacy/arm/apps_elf.c tools/sim.c -o $@
verify:
	cd backup && sha256sum -c SHA256SUMS
check: all legacy-arm build/pios verify build/hello.elf build/bench.elf build/pkg.elf build/sky.elf build/probe.elf
	clang $(FLAGS) -Ivendor/fpdoom/fpdoom tests/channel.c -o build/test-channel
	build/test-channel
	$(LEGACY_PY) tests/check.py
	$(LEGACY_PY) tests/pkg_cli.py
	$(LEGACY_PY) tests/rtc_arm.py
	$(LEGACY_PY) tests/keylight_arm.py
	$(PY) tests/keypad_matrix.py
	$(LEGACY_PY) tests/repository.py
	$(LEGACY_PY) tests/file_cli.py
	$(LEGACY_PY) tests/job_control.py
	$(LEGACY_PY) tests/pty_stream.py
	$(LEGACY_PY) tests/listing_stream.py
	PIOS_ARM_BUILD=build uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B tests/lazy_ro/run_existing.py tests/local_output_stream.py
	$(LEGACY_PY) tests/console_actions.py
	$(MAKE) check-battery
	$(MAKE) check-ptmx
	$(MAKE) check-wm
	$(MAKE) check-uinput
	$(MAKE) check-local-session
	$(MAKE) check-services
	$(CC) -Wall -Wextra -I. -Iinclude tests/rotate.c -o build/test-rotate
	build/test-rotate
	$(CC) -Wall -Wextra -I. tests/scanout.c -o build/test-scanout
	build/test-scanout
	$(PY) tests/lcdc.py
	PIOS_ARM_BUILD=build-legacy uv run --no-project --with unicorn --with pynacl --with pyfatfs --with "setuptools<81" python -B tests/display.py
	PIOS_ARM_BUILD=build-legacy uv run --no-project --with unicorn --with pynacl --with pyfatfs --with "setuptools<81" python -B tests/console_boot.py
	PIOS_ARM_BUILD=build-legacy uv run --no-project --with unicorn --with pynacl --with pyfatfs --with "setuptools<81" python -B tests/console_home.py
	PIOS_ARM_BUILD=build-legacy uv run --no-project --with unicorn --with pynacl --with pyfatfs --with "setuptools<81" python -B tests/console_status.py
	PIOS_ARM_BUILD=build-legacy uv run --no-project --with unicorn --with pynacl --with pyfatfs --with "setuptools<81" python -B tests/console_chords.py
	python3 -B tests/console_companion.py
	$(MAKE) check-screenshot-shortcut
	$(LEGACY_PY) tests/sessions_abi.py
	$(LEGACY_PY) tests/remote_top.py
	$(LEGACY_PY) tests/console_reconnect.py
	$(LEGACY_PY) tests/terminal_sessions.py
	$(LEGACY_PY) tests/local_vts.py
	PIOS_ARM_BUILD=build-legacy uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B tests/shell_profiles.py
	$(LEGACY_PY) tests/preemption.py
	$(LEGACY_PY) tests/proc.py
	$(PY) tests/usb_watch.py
.PHONY: check-rtc
.PHONY: check-wm
build/wmprobe.elf: tests/wm_client.c usr/user_rt.c usr/user.h usr/env.h include/pios/wm.h include/pios/proc.h | build
	clang --target=arm-none-eabi -fuse-ld=lld -Os -mthumb -march=armv5te -ffreestanding -nostdlib -fno-pie -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -Wall -Wextra -Werror -Iinclude -Iusr -Wl,-T,arch/arm/user.ld -Wl,-e,_start -Wl,--gc-sections -Wl,-n -Wl,--strip-all $< usr/user_rt.c -o $@
check-wm: arm build/wmprobe.elf
	PIOS_ARM_BUILD=build uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B tests/lazy_ro/run_existing.py tests/wm_arm.py
.PHONY: check-keep-awake
build/idleprobe.elf: tests/idle_inhibit_client.c usr/user_rt.c usr/user.h usr/env.h include/pios/display.h include/pios/light.h include/pios/wm.h include/pios/input.h include/pios/proc.h | build
	clang --target=arm-none-eabi -fuse-ld=lld -Os -mthumb -march=armv5te -ffreestanding -nostdlib -fno-pie -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -Wall -Wextra -Werror -Iinclude -Iusr -Wl,-T,arch/arm/user.ld -Wl,-e,_start -Wl,--gc-sections -Wl,-z,max-page-size=4096 -Wl,--strip-all $< usr/user_rt.c -o $@
check-keep-awake: arm build/idleprobe.elf
	PIOS_ARM_BUILD=build uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B tests/lazy_ro/run_existing.py tests/idle_inhibit_arm.py
.PHONY: check-uinput
build/uinputprobe.elf: tests/uinput_probe.c usr/user_rt.c usr/user.h include/pios/input.h | build
	clang --target=arm-none-eabi -fuse-ld=lld -Os -mthumb -march=armv5te -ffreestanding -nostdlib -fno-pie -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -Wall -Wextra -Werror -Iinclude -Iusr -Wl,-T,arch/arm/user.ld -Wl,-e,_start -Wl,--gc-sections -Wl,-n -Wl,--strip-all $< usr/user_rt.c -o $@
check-uinput: arm build/uinputprobe.elf
	$(MAKE) -C "$(PIOS_APPS)/keytap" $(APP_FIXTURE)
	$(MAKE) -C "$(PIOS_APPS)/desktop" $(APP_FIXTURE)
	$(MAKE) -C "$(PIOS_APPS)/terminal" $(APP_FIXTURE)
	PIOS_ARM_BUILD=build uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B tests/lazy_ro/run_existing.py tests/uinput_arm.py
.PHONY: check-local-session
check-local-session: arm legacy-arm
	$(MAKE) -C "$(PIOS_APPS)/desktop" $(APP_FIXTURE)
	$(MAKE) -C "$(PIOS_APPS)/terminal" $(APP_FIXTURE)
	PIOS_ARM_BUILD=build uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B tests/lazy_ro/run_existing.py tests/local_session.py
	PIOS_ARM_BUILD=build-legacy uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B tests/local_session.py --remote-only
.PHONY: check-services
build/serviceprobe.elf: tests/service_probe.c usr/user_rt.c usr/user.h include/pios/proc.h arch/arm/user.ld | build
	clang --target=arm-none-eabi -fuse-ld=lld -Os -mthumb -march=armv5te -ffreestanding -nostdlib -fno-pie -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -Wall -Wextra -Werror -Iinclude -Iusr -Wl,-T,arch/arm/user.ld -Wl,-e,_start -Wl,--gc-sections -Wl,-n -Wl,--strip-all $< usr/user_rt.c -o $@
check-services: arm build/serviceprobe.elf
	PIOS_ARM_BUILD=build uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B tests/lazy_ro/run_existing.py tests/services_arm.py
	PIOS_ARM_BUILD=build uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B tests/lazy_ro/run_existing.py tests/service_logs.py
.PHONY: check-screenshot-shortcut
check-screenshot-shortcut: arm build/wmprobe.elf
	$(MAKE) -C "$(PIOS_APPS)/screenshot" $(APP_FIXTURE)
	$(MAKE) -C "$(PIOS_APPS)/breakout" $(APP_FIXTURE)
	$(MAKE) -C "$(PIOS_APPS)/keytap" $(APP_FIXTURE)
	PIOS_ARM_BUILD=build uv run --no-project --with unicorn --with pynacl --with pyfatfs --with pillow --with 'setuptools<81' python -B tests/lazy_ro/run_existing.py tests/screenshot_shortcut.py

check-rtc: legacy-arm
	$(LEGACY_PY) tests/rtc_arm.py

check-proc: legacy-arm
	$(LEGACY_PY) tests/proc.py -v
.PHONY: check-ptmx
build/ptyprobe.elf: tests/ptmx_client.c usr/user_rt.c usr/user.h usr/env.h include/pios/proc.h include/pios/termios.h arch/arm/user.ld | build
	clang --target=arm-none-eabi -fuse-ld=lld -Os -mthumb -march=armv5te -ffreestanding -nostdlib -fno-pie -fno-stack-protector -fno-unwind-tables -Wall -Wextra -Werror -Iinclude -Iusr -Wl,-T,arch/arm/user.ld -Wl,-e,_start -Wl,--gc-sections -Wl,-n -Wl,--strip-all $< usr/user_rt.c -o $@
check-ptmx: arm build/ptyprobe.elf
	PYTHONPATH=tools uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B tests/ptmx_arm.py

boot: usb-image
	FPHELPER="$(FPHELPER)" PIOS_USB_BIN="$(BIN)" tools/pios-usb boot
clean:
	rm -rf build build-legacy build-pan-test

.PHONY: app-catalog
build/hello.elf: usr/app_hello.c usr/user.h include/pios/proc.h include/pios/bin.h usr/cli.h arch/arm/user.ld | build
	clang --target=arm-none-eabi -fuse-ld=lld -Os -mthumb -march=armv5te -ffreestanding -nostdlib -fno-pie -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -Iinclude -Wl,-T,arch/arm/user.ld -Wl,-e,_start -Wl,--gc-sections -Wl,-z,max-page-size=4096 -Wl,--strip-all $< -o $@
build/bench.elf: usr/app_bench.c usr/user_rt.c usr/user.h usr/env.h include/pios/proc.h include/pios/bin.h usr/cli.h arch/arm/user.ld | build
	clang --target=arm-none-eabi -fuse-ld=lld -Os -mthumb -march=armv5te -ffreestanding -nostdlib -fno-pie -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -Wall -Wextra -Werror -Iinclude -Wl,-T,arch/arm/user.ld -Wl,-e,_start -Wl,--gc-sections -Wl,-z,max-page-size=4096 -Wl,--strip-all usr/app_bench.c usr/user_rt.c -o $@
build/probe.elf: tests/session_app.c include/pios/input.h usr/user_rt.c usr/user.h usr/env.h include/pios/proc.h include/pios/bin.h usr/cli.h include/pios/display.h include/pios/keys.h arch/arm/user.ld | build
	clang --target=arm-none-eabi -fuse-ld=lld -Os -mthumb -march=armv5te -ffreestanding -nostdlib -fno-pie -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -Wall -Wextra -Werror -Iinclude -Iusr -Wl,-T,arch/arm/user.ld -Wl,-e,_start -Wl,--gc-sections -Wl,-z,max-page-size=4096 -Wl,--strip-all tests/session_app.c usr/user_rt.c -o $@
build/sky.elf: usr/app_sky.c usr/graphics.h include/pios/input.h usr/user_rt.c usr/user.h usr/env.h include/pios/proc.h include/pios/bin.h usr/cli.h include/pios/display.h include/pios/keys.h arch/arm/user.ld | build
	clang --target=arm-none-eabi -fuse-ld=lld -Os -mthumb -march=armv5te -ffreestanding -nostdlib -fno-pie -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -Wall -Wextra -Werror -Iinclude -Wl,-T,arch/arm/user.ld -Wl,-e,_start -Wl,--gc-sections -Wl,-z,max-page-size=4096 -Wl,--strip-all usr/app_sky.c usr/user_rt.c -o $@
PKG_APP_DEPS := include/pios/pkg_version.h include/pios/release.h include/pios/bootctl.h usr/app_pkg.c usr/pkg_cli.h usr/pkg_config_user.h include/pios/pkg_config.h usr/user_rt.c usr/user.h usr/env.h include/pios/proc.h include/pios/bin.h usr/cli.h arch/arm/user.ld
PKG_BUILD = clang --target=arm-none-eabi -fuse-ld=lld -Os -mthumb -march=armv5te -ffreestanding -nostdlib -fno-pie -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -Wall -Wextra -Werror -Iinclude -Wl,-T,arch/arm/user.ld -Wl,-e,_start -Wl,--gc-sections -Wl,-z,max-page-size=4096 -Wl,--strip-all $(1) usr/app_pkg.c usr/user_rt.c -o $@
build/pkg.elf: $(PKG_APP_DEPS) | build
	$(call PKG_BUILD)
# Test-only releases really compile both metadata and CLI for the requested version.
build/test-pkg-%.elf: $(PKG_APP_DEPS) | build
	$(call PKG_BUILD,-DPKG_VERSION='"$*"')
app-catalog: build/hello.elf build/bench.elf build/pkg.elf build/sky.elf
	python3 tools/packages.py --out build/catalog hello=build/hello.elf bench=build/bench.elf pkg=build/pkg.elf sky=build/sky.elf
.PHONY: sim
.PHONY: check-battery
check-battery: legacy-arm
	$(CC) $(FLAGS) tests/charger.c drivers/power/charger.c -o build/test-charger
	build/test-charger
	$(CC) $(FLAGS) tests/battery_gauge.c -o build/test-gauge
	build/test-gauge
	$(CC) $(FLAGS) tests/battery.c drivers/power/battery.c -o build/test-battery
	build/test-battery
	$(LEGACY_PY) tests/battery_arm.py
sim: build/pios
	./build/pios

.PHONY: emulator preview check-preview
SSH_PORT ?= 2222
emulator: pan-test-build emu-arm-clock
	uv run --no-project --with pygame-ce --with unicorn --with pynacl --with pyte==0.8.2 --with pyfatfs --with 'setuptools<81' python -B tools/emulator.py --ssh --ssh-port "$(SSH_PORT)" $(if $(SSH_CARD),--ssh-card "$(SSH_CARD)")
.PHONY: emu-arm-clock
emu-arm-clock:
	@$(MAKE) --no-print-directory build/emulator-arm-clock.so || printf '%s\n' 'Native emulator clock unavailable; using Python fallback.'
build/emulator-arm-clock.so: tools/arm_clock.c | build
	@set -e; \
	u=$$(uv run --no-project --with unicorn python -B -c 'import pathlib, unicorn; print(pathlib.Path(unicorn.__file__).parent)'); \
	tmp=$$(mktemp "$@.XXXXXX"); trap 'rm -f "$$tmp"' EXIT; \
	$(CC) -O3 -Wall -Wextra -Werror -fPIC -shared -I"$$u/include" $< -o "$$tmp"; \
	mv "$$tmp" $@

.PHONY: check-emulator-clock
check-emulator-clock: build/emulator-arm-clock.so
	$(PY) tests/emulator_clock.py

preview: legacy-arm
	PIOS_ARM_BUILD=build-legacy SDL_VIDEODRIVER=dummy PIOS_PREVIEW=1 uv run --no-project --with pygame-ce --with unicorn --with pynacl python -B tools/emulator.py
check-preview: legacy-arm build/bench.elf
	PIOS_ARM_BUILD=build-legacy uv run --no-project --with pygame-ce --with unicorn --with pynacl python -B tests/emulator_tabs.py

# Exercise the overlay packet and lifetime from independent guest apps.
.PHONY: check-overlay
check-overlay: arm
	$(MAKE) -C "$(PIOS_APPS)/overlay-demo" $(APP_FIXTURE) check

.PHONY: check-firmware
check-firmware: verify legacy-arm
	$(LEGACY_PY) tests/check.py --firmware "$(FPHELPER)"

.PHONY: check-internet
check-internet: legacy-arm
	$(LEGACY_PY) tests/internet.py

.PHONY: emu-console
emu-console:
	python3 -B tools/emulator_ssh.py --connect

.PHONY: check-emulator-ssh
check-emulator-ssh: pan-test-build emu-arm-clock
	uv run --no-project --with pygame-ce --with unicorn --with pynacl --with pyte==0.8.2 python -B tests/emulator_ssh.py
	uv run --no-project --with pygame-ce --with unicorn --with pynacl python -B tests/emulator_layout.py

.PHONY: check-fhs-dirs
check-fhs-dirs: legacy-arm
	PIOS_ARM_BUILD=build-legacy uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B tests/lazy_ro/run_existing.py tests/fhs_dirs.py

.PHONY: check-fhs
# Real ELF execution and FatFs on disposable images; no handset or live SD.
check-fhs: check-fhs-dirs
	@set -e; for test in fhs_runtime tmp_quota fat_space tmp_reaper fhs_stock sd_inbox; do \
		PIOS_ARM_BUILD=build-legacy uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' \
		python -B tests/lazy_ro/run_existing.py tests/$$test.py; \
	done

.PHONY: check-storage
check-storage: legacy-arm verify build/hello.elf build/syscfg-fat.so
	$(LEGACY_PY) tests/pkg_bootstrap.py
	PIOS_ARM_BUILD=build-legacy sh tests/mmc/run.sh
	sh tests/mtd/check.sh
	sh tests/swap_store.sh
	PIOS_ARM_BUILD=build-legacy uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B tests/fstab.py
	PIOS_ARM_BUILD=build-legacy uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B tests/disks.py
	PIOS_ARM_BUILD=build-legacy uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B tests/seekable_filters.py

.PHONY: logs
logs:
	@for log in "$(HOME)/.local/state/pios/log/"*.log; do if test -f "$$log"; then echo "$$log"; tail -n 40 "$$log"; fi; done

.PHONY: usb-image queue-usb
usb-image:
	tools/pios-usb image
queue-usb: usb-image
	tools/pios-usb queue

.PHONY: pan-deps pan check-pan boot-pan
pan-deps:
	python3 tools/pan_deps.py

ARM_FLAGS = -f ../arch/arm/Makefile SDK=$(CURDIR)/vendor/fpdoom SYSDIR=$(CURDIR)/vendor/fpdoom/fpdoom CHIP=1 CC="clang --target=arm-none-eabi -fuse-ld=lld" OBJCOPY=llvm-objcopy EXTRA_CFLAGS="-DAPP_MEM_RESERVE -idirafter $(CURDIR)/vendor/fpdoom/newlib"

# Compatibility aliases; normal builds, boots and queue entries now use PAN.
pan: arm
boot-pan: boot

.PHONY: pan-test-build
pan-test-build: pan-deps build/pack_reloc
	install -D build/pack_reloc build-pan-test/pack_reloc
	$(MAKE) -C build-pan-test $(ARM_FLAGS) PAN=1 PAN_TEST=1 all
	$(CC) -Wall -Wextra tests/pan_gateway.c -o build-pan-test/gateway $$(pkg-config --cflags --libs slirp)

check-pan: pan-test-build build/hello.elf emu-arm-clock
	$(CC) -Wall -Wextra -Inet/pan tests/pan_radio.c -o build/test-pan-radio
	build/test-pan-radio
	$(CC) -Wall -Wextra -I. -Inet/pan -Ibuild-pan-src/lwip/src/include tests/pan_tx.c -o build/test-pan-tx
	build/test-pan-tx
	$(CC) -Wall -Wextra -Inet/pan tests/pan_rx.c -o build/test-pan-rx
	build/test-pan-rx
	$(CC) -Wall -Wextra -Inet/pan tests/pan_mail_irq.c -o build/test-pan-mail-irq
	build/test-pan-mail-irq
	uv run --no-project --with unicorn python -B tests/pan_irq.py build-pan-test
	uv run --no-project --with unicorn python -B tests/pan_pairing.py build-pan-test
	$(MAKE) -C "$(PIOS_APPS)/speedtest" $(APP_FIXTURE) all
	uv run --no-project --with unicorn --with pynacl python -B tests/pan_control.py
	uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B tests/pan_ssh.py
	PIOS_ARM_BUILD=build-pan-test uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B tests/console_home.py
	PIOS_ARM_BUILD=build-pan-test uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B tests/console_status.py
	uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B tests/pan_bonds.py
	uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B tests/pan_keys.py
	uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B tests/pan_sftp.py
	uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B tests/pan_repo_stream.py

.PHONY: queue-pan
queue-pan: queue-usb

.PHONY: check-audio
check-audio: arm
	$(PY) tests/audio_pmu_boot_arm.py
	$(PY) tests/audio_arm.py
	$(CC) $(FLAGS) -Inet/pan tests/audio_route.c -o build/test-audio-route
	build/test-audio-route
	$(CC) -O2 -ffunction-sections -fdata-sections -Wl,--gc-sections -DPIOS_PAN -I. -Iinclude -Inet/pan -Ibuild-pan-src/btstack/src -Ibuild-pan-src/btstack/3rd-party/bluedroid/encoder/include tests/a2dp_audio.c build-pan-src/btstack/src/btstack_util.c build-pan-src/btstack/src/classic/btstack_sbc_encoder_bluedroid.c build-pan-src/btstack/3rd-party/bluedroid/encoder/srce/*.c -lsbc -o build/test-a2dp
	build/test-a2dp

.PHONY: check-core check-security check-mm check-all
check-core: check-proc check-security
check-security: legacy-arm
	$(LEGACY_PY) tests/proc.py ProcTests.test_credentials ProcTests.test_fd_fat_spawn_and_tmp_elf ProcTests.test_mmu_isolation_data_abort_and_efault
	PYTHONPATH=tools $(LEGACY_PY) tests/credentials.py
check-mm: legacy-arm
	$(LEGACY_PY) tests/proc.py ProcTests.test_heap_exhaustion ProcTests.test_memory_accounts ProcTests.test_oom_kill_and_retry
	$(LEGACY_PY) tests/anon_reclaim.py
check-all:
	$(MAKE) check-core check-mm
	$(MAKE) check
	$(MAKE) check-storage
	$(MAKE) check-pan
	$(MAKE) check-audio check-wm check-peripherals

.PHONY: check-peripherals
check-peripherals: arm check-sim
	PIOS_ARM_BUILD=build uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B tests/audio_volume_arm.py
	PIOS_ARM_BUILD=build uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B tests/vibrator_arm.py

.PHONY: check-sim
check-sim: legacy-arm
	$(CC) $(FLAGS) tests/sim_engine.c drivers/sim/sim_engine.c -o build/test-sim-engine
	build/test-sim-engine
	$(LEGACY_PY) tests/sim_arm.py

.PHONY: check-mic
check-mic: arm
	$(PY) tests/microphone_arm.py

build/micprobe.elf: tests/mic_probe.c usr/user.h usr/user_rt.c include/pios/mic.h | build
	clang --target=arm-none-eabi -fuse-ld=lld -Os -mthumb -march=armv5te -ffreestanding -nostdlib -fno-pie -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -Wall -Wextra -Werror -Iinclude -Iusr -Wl,-T,arch/arm/user.ld -Wl,-e,_start -Wl,--gc-sections -Wl,-z,max-page-size=4096 -Wl,--strip-all $< usr/user_rt.c -o $@

.PHONY: boot-ab check-boot-ab
boot-ab: build/libpios-ab.so build/ab-arm.elf
AB_SRC = boot/ab.c crypto/monocypher.c
AB_DEPS = $(AB_SRC) boot/ab.h crypto/monocypher.h
build/libpios-ab.so: $(AB_DEPS) | build
	cc $(FLAGS) -fPIC -shared $(AB_SRC) -o $@
build/ab-arm.elf: $(AB_DEPS) vendor/fpdoom/fpdoom/asmcode.s | build
	clang --target=arm-none-eabi -march=armv5te -marm -Oz -I. -ffreestanding -ffunction-sections -fdata-sections -nostdlib -fuse-ld=lld -Wl,-Ttext=0x10000,--entry=ab_choose,--undefined=ab_load,--undefined=ab_install,--undefined=ab_confirm,--gc-sections $(AB_SRC) vendor/fpdoom/fpdoom/asmcode.s -o $@
check-boot-ab: boot-ab
	cc $(FLAGS) -DPIOS_NOR_BOOT tests/live_update.c boot/vita/live.c net/package.c $(AB_SRC) -o build/test-live-update
	./build/test-live-update
	$(PY) tests/boot_ab.py
	$(PY) tests/boot_mincrypto.py

.PHONY: ab-verifier
AB_OUT ?= build
ab-verifier: | build
	mkdir -p "$(AB_OUT)"
	python3 -c 'import pathlib,sys; k=pathlib.Path(sys.argv[1]).read_bytes(); assert len(k)==32 and any(k); print(",".join(map(str,k)))' "$(AB_PUBLIC)" >"$(AB_OUT)/ab_public.inc"
	clang --target=arm-none-eabi -march=armv5te -marm -Oz -I. -Iinclude -Iusr -I"$(AB_OUT)" -ffreestanding -ffunction-sections -fdata-sections -nostdlib -fuse-ld=lld -Wl,-T,arch/arm/user.ld,--entry=_start,--gc-sections,-z,max-page-size=4096,--strip-all boot/verify.c $(AB_SRC) vendor/fpdoom/fpdoom/asmcode.s -o "$(AB_OUT)/abverify.elf"

# Independent reset image. No deployment or device access from these rules.
VITA_OUT = build-vita
VITA_CC = clang $(if $(filter 1,$(VITA_V2)),-DPIOS_NOR_V2) --target=arm-none-eabi -march=armv5te -marm -Oz -ffreestanding -fno-builtin -fdata-sections -ffunction-sections -I. -I$(VITA_OUT)
VITA_LOADER = $(addprefix $(VITA_OUT)/,reset.o cold.o stage.o splash.o failure.o watchdog.o nor.o ab.o monocypher.o)
.PHONY: vita-loader vita-kernel FORCE_PUBLIC
$(VITA_OUT):
	mkdir -p $@
$(VITA_OUT)/ab_public.inc: FORCE_PUBLIC | $(VITA_OUT)
	@python3 -c 'import pathlib,sys; k=pathlib.Path(sys.argv[1]).read_bytes(); assert len(k)==32 and any(k); print(",".join(map(str,k)))' "$(AB_PUBLIC)" >$@.new
	@cmp -s $@.new $@ || mv $@.new $@
$(VITA_OUT)/stage.o: $(VITA_OUT)/ab_public.inc
$(VITA_OUT)/nor.o: boot/vita/sfc_command.h boot/vita/sfc_poll.h boot/vita/sr_volatile.h vendor/fpdoom/fpdoom/sfc.h
$(VITA_OUT)/cold.o $(VITA_OUT)/splash.o: boot/vita/early_adi.h
$(VITA_OUT)/cold.o: vendor/fpdoom/fpdoom/init_sc6531e.h
$(VITA_OUT)/splash.o: boot/vita/splash.h drivers/video/boot-logo-render.h drivers/video/boot-logo.h vendor/fpdoom/fpdoom/lcd_vita_iv.h
$(VITA_OUT)/stage.o: boot/vita/splash.h
$(VITA_LOADER): boot/vita/layout2.h
$(VITA_OUT)/failure.o: boot/vita/splash.h drivers/video/font.h
$(VITA_OUT)/%.o: boot/vita/%.c boot/vita/board.h boot/ab.h | $(VITA_OUT)
	$(VITA_CC) -Wall -Wextra -Werror -c $< -o $@
$(VITA_OUT)/reset.o: boot/vita/reset.s boot/vita/layout2.h | $(VITA_OUT)
	$(VITA_CC) -x assembler-with-cpp -c $< -o $@
$(VITA_OUT)/ab.o: boot/ab.c boot/ab.h | $(VITA_OUT)
	$(VITA_CC) -c $< -o $@
$(VITA_OUT)/monocypher.o: crypto/monocypher.c crypto/monocypher.h | $(VITA_OUT)
	$(VITA_CC) -c $< -o $@
vita-loader: $(VITA_LOADER) boot/vita/loader.ld
	$(VITA_CC) -nostdlib -fuse-ld=lld -Wl,-T,boot/vita/loader.ld,--gc-sections,--undefined=vita_install $(VITA_LOADER) vendor/fpdoom/fpdoom/asmcode.s -o $(VITA_OUT)/loader.elf
	llvm-objcopy -O binary $(VITA_OUT)/loader.elf $(VITA_OUT)/loader.bin
	llvm-size $(VITA_OUT)/loader.elf
VITA_BACKUP ?= backup
$(VITA_OUT)/board_data.c: tools/embed.py tools/vita_board.py tools/bt_packet.py tools/bluetooth_probe.py $(VITA_BACKUP)/leitura1.bin $(VITA_BACKUP)/leitura2.bin $(VITA_BACKUP)/SHA256SUMS | $(VITA_OUT)
	$(PY) tools/vita_board.py "$(FPHELPER)" $(VITA_OUT)/board.bin --backup "$(VITA_BACKUP)"
	python3 tools/embed.py $(VITA_OUT)/board.bin $@ board_data --align4
vita-kernel: pan-deps build/pack_reloc $(VITA_OUT)/board_data.c | $(VITA_OUT)
	install -D build/pack_reloc $(VITA_OUT)/pack_reloc
	$(MAKE) -C $(VITA_OUT) $(ARM_FLAGS) PAN=1 VITA_NOR=1 all
	python3 tools/check_ram.py $(VITA_OUT)/pios.bin $(VITA_OUT)/arm/pios.elf
	python3 tools/pack_nor.py $(VITA_OUT)

.PHONY: check-nor-builtins
check-nor-builtins: vita-kernel
	$(PY) tests/nor_builtin.py $(VITA_OUT)
	PIOS_ARM_BUILD=$(VITA_OUT) uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B tests/shell_profiles.py

.PHONY: check-nor-coreutils
check-nor-coreutils: vita-kernel
	$(MAKE) -C "$(PIOS_APPS)/coreutils" $(APP_FIXTURE) all
	PIOS_ARM_BUILD=$(VITA_OUT) uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B tests/nor_coreutils.py build/coreutils.elf

.PHONY: check-vita-reset
check-vita-reset: boot-ab vita-kernel
	$(CC) $(FLAGS) -DHOST_TEST tests/nor_lz4.c boot/vita/packed/unpack.c -llz4 -o build/test-nor-lz4
	build/test-nor-lz4
	$(PY) tests/pios_usb.py
	@mkdir -p $(VITA_OUT)/test
	PYTHONPATH=tools python3 -c 'import boot_ab; from pathlib import Path; Path("$(VITA_OUT)/test/pub").write_bytes(boot_ab.keys(bytes(range(32)))[1])'
	$(MAKE) vita-loader AB_PUBLIC=$(VITA_OUT)/test/pub VITA_OUT=$(VITA_OUT)/test
	VITA_OUT=$(VITA_OUT) $(PY) tests/vita_nor.py
	$(PY) tests/splash_handoff.py $(VITA_OUT)

.PHONY: vita-probe
vita-probe: build/pack_reloc
	mkdir -p build-probe
	$(MAKE) -C build-probe $(filter-out -f ../arch/arm/Makefile,$(ARM_FLAGS)) -f ../boot/vita/diagnostic.mk all
.PHONY: check-vita-probe
check-vita-probe: vita-probe
	$(PY) tests/vita_probe.py

.PHONY: vita-probe-os
vita-probe-os: pan-deps build/pack_reloc
	install -D build/pack_reloc build-probe-os/pack_reloc
	$(MAKE) -C build-probe-os $(ARM_FLAGS) PAN=1 VITA_PROBE=1 all
	python3 tools/check_ram.py build-probe-os/pios.bin build-probe-os/arm/pios.elf

.PHONY: check-sr-trial
check-sr-trial: pan-deps build/pack_reloc
	install -D build/pack_reloc build-sr-trial/pack_reloc
	$(MAKE) -C build-sr-trial $(ARM_FLAGS) PAN=1 VITA_PROBE=1 SR_TRIAL=1 all
	python3 tools/check_ram.py build-sr-trial/pios.bin build-sr-trial/arm/pios.elf
	$(PY) tests/sr_trial.py

# RAM status-register test only. No erase or program routines.
.PHONY: check-sr-v2
check-sr-v2: pan-deps build/pack_reloc
	install -D build/pack_reloc build-sr-v2/pack_reloc
	$(MAKE) -C build-sr-v2 $(ARM_FLAGS) PAN=1 VITA_PROBE=1 SR_TRIAL=1 SR_SECTOR_TEST=1 all
	python3 tools/check_ram.py build-sr-v2/pios.bin build-sr-v2/arm/pios.elf
	VITA_BACKUP="$(VITA_BACKUP)" PIOS_SR_SECTOR_TEST=1 $(PY) tests/sr_trial.py

.PHONY: check-sector-trial
check-sector-trial: pan-deps build/pack_reloc
	install -D build/pack_reloc build-sector-trial/pack_reloc
	$(MAKE) -C build-sector-trial $(ARM_FLAGS) PAN=1 VITA_PROBE=1 SECTOR_TRIAL=1 all
	python3 tools/check_ram.py build-sector-trial/pios.bin build-sector-trial/arm/pios.elf
	$(PY) tests/sector_trial.py

# Optional RAM-only readback monitor with independent USB recovery LCD.
# This target only builds/tests; it never touches a physical handset.
RECOVERY_OUT ?= build-recovery
RECOVERY_CC = clang --target=arm-none-eabi -march=armv5te -marm -Oz -ffreestanding -fno-builtin -ffunction-sections -fdata-sections -I. -Iboot/vita/recovery -Ivendor/fpdoom/fpdoom -DCHIP=1 -DPIOS_USB_RECOVERY
RECOVERY_OBJS = $(addprefix $(RECOVERY_OUT)/,start.o recovery.o recovery_lcd.o recovery_ui.o usbio.o asmcode.o)
.PHONY: vita-recovery-readonly check-vita-recovery-readonly
$(RECOVERY_OUT):
	mkdir -p $@
$(RECOVERY_OUT)/%.o: boot/vita/recovery/%.c boot/vita/recovery/recovery_ui.h boot/vita/board.h | $(RECOVERY_OUT)
	$(RECOVERY_CC) -c $< -o $@
$(RECOVERY_OUT)/recovery_lcd.o: vendor/fpdoom/fpdoom/lcd_vita_iv.h drivers/power/shutdown.h drivers/power/battery_internal.h
$(RECOVERY_OUT)/recovery_ui.o: drivers/video/font.h
$(RECOVERY_OUT)/start.o: boot/vita/recovery/start.s | $(RECOVERY_OUT)
	$(RECOVERY_CC) -c $< -o $@
$(RECOVERY_OUT)/usbio.o: vendor/fpdoom/fpdoom/usbio.c vendor/fpdoom/fpdoom/usbio.h vendor/fpdoom/fpdoom/common.h | $(RECOVERY_OUT)
	$(RECOVERY_CC) -c $< -o $@
$(RECOVERY_OUT)/asmcode.o: vendor/fpdoom/fpdoom/asmcode.s | $(RECOVERY_OUT)
	$(RECOVERY_CC) -c $< -o $@
vita-recovery-readonly: $(RECOVERY_OBJS) boot/vita/recovery/probe.ld
	$(RECOVERY_CC) -nostdlib -fuse-ld=lld -Wl,-T,boot/vita/recovery/probe.ld,--gc-sections $(RECOVERY_OBJS) -o $(RECOVERY_OUT)/recovery.elf
	llvm-objcopy -O binary $(RECOVERY_OUT)/recovery.elf $(RECOVERY_OUT)/recovery.bin
	sha256sum $(RECOVERY_OUT)/recovery.bin
check-vita-recovery-readonly: vita-recovery-readonly
	$(PY) tests/vita_recovery_host.py
	$(PY) tests/vita_recovery_arm.py $(RECOVERY_OUT)

# Dedicated USB RAM image only. Does not modify the USB queue or A/B state.
.PHONY: check-trim-probe
check-trim-probe: pan-deps build/pack_reloc
	install -D build/pack_reloc build-trim/pack_reloc
	$(MAKE) -C build-trim $(ARM_FLAGS) PAN=1 all
	python3 tools/check_ram.py build-trim/pios.bin build-trim/arm/pios.elf
	$(PY) tests/trim_probe.py

# Native storage adapter for safe offline migration on disposable regular images.
build/syscfg-fat.so: tools/syscfg_image.c vendor/fatfs/ff.c vendor/fatfs/ffunicode.c vendor/fatfs/ffconf.h | build
	$(CC) -shared -fPIC -O2 -I. tools/syscfg_image.c vendor/fatfs/ff.c vendor/fatfs/ffunicode.c -o $@

.PHONY: check-sysconfig
check-sysconfig: build/syscfg-fat.so pan-test-build emu-arm-clock build/pkg.elf
	python3 -B tests/sysconfig_layout.py
	uv run --no-project --with unicorn --with pynacl python -B tests/sysconfig_arm.py
	uv run --no-project --with unicorn --with pynacl python -B tests/pkg_config_arm.py
	$(MAKE) -C "$(PIOS_APPS)/speedtest" $(APP_FIXTURE) all
	uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B tests/pan_bonds.py --syscfg3
	uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B tests/pan_ssh.py --syscfg3

# Separate, offline target. Never select this geometry for ordinary releases.
V2_OUT := build-reclaim
.PHONY: nor-v2 check-nor-v2
$(V2_OUT)/profile.inc: tools/vita_profile.py $(VITA_BACKUP)/leitura1.bin $(VITA_BACKUP)/leitura2.bin
	mkdir -p $(V2_OUT)
	python3 -B tools/vita_profile.py $@ "$(VITA_BACKUP)"
nor-v2: pan-deps build/pack_reloc $(V2_OUT)/profile.inc $(V2_OUT)/camera.inc boot-ab
	$(MAKE) VITA_OUT=$(V2_OUT) $(V2_OUT)/board_data.c
	install -D build/pack_reloc $(V2_OUT)/pack_reloc
	$(MAKE) -C $(V2_OUT) $(ARM_FLAGS) PAN=1 VITA_NOR=1 VITA_V2=1 all
	python3 tools/check_ram.py $(V2_OUT)/pios.bin $(V2_OUT)/arm/pios.elf
	python3 tools/pack_nor.py $(V2_OUT) --v2
	mkdir -p $(V2_OUT)/test
	PYTHONPATH=tools python3 -c 'import boot_ab; from pathlib import Path; Path("$(V2_OUT)/test/pub").write_bytes(boot_ab.keys(bytes(range(32)))[1])'
	$(MAKE) vita-loader AB_PUBLIC=$(V2_OUT)/test/pub VITA_OUT=$(V2_OUT)/test VITA_V2=1
check-nor-v2: nor-v2 check-live-v2
	VITA_BACKUP="$(VITA_BACKUP)" $(PY) tests/nor_v2.py

.PHONY: check-live-v2
check-live-v2: | build
	$(CC) $(FLAGS) -DPIOS_NOR_BOOT -DPIOS_NOR_V2 tests/live_update.c boot/vita/live.c net/package.c $(AB_SRC) -o build/test-live-v2
	build/test-live-v2
	$(CC) $(FLAGS) -DPIOS_NOR_BOOT -DPIOS_NOR_V2 -DTEST_FULL_BANK tests/live_update.c boot/vita/live.c net/package.c $(AB_SRC) -o build/test-full-v2
	build/test-full-v2

.PHONY: check-crash
check-crash: | build
	$(CC) -std=c11 -Wall -Wextra -Werror -I. -Iinclude tests/crash.c -o build/test-crash
	build/test-crash

.PHONY: check-kmsg
check-kmsg: | build
	$(CC) -std=c11 -Wall -Wextra -I. -Iinclude tests/kmsg.c vendor/fatfs/ff.c vendor/fatfs/ffunicode.c -o build/test-kmsg
	rm -f build/kmsg.img
	truncate -s 40M build/kmsg.img
	mkfs.fat -F 32 -s 1 build/kmsg.img >/dev/null
	build/test-kmsg build/kmsg.img

.PHONY: check-kmsg-arm
check-kmsg-arm: nor-v2
	PIOS_ARM_BUILD=$(V2_OUT) uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B tests/kmsg_arm.py

.PHONY: check-crash-arm
check-crash-arm: vita-kernel
	VITA_OUT=$(VITA_OUT) $(PY) tests/crash_arm.py

# Keep the writer separate from the independently tested read-only binary.
.PHONY: vita-usb-installer
vita-usb-installer: $(filter-out $(RECOVERY_OUT)/recovery.o,$(RECOVERY_OBJS))
	python3 -c 'import pathlib,sys; k=pathlib.Path(sys.argv[1]).read_bytes(); assert len(k)==32 and any(k); print(",".join(map(str,k)))' "$(AB_PUBLIC)" >$(RECOVERY_OUT)/ab_public.inc
	$(RECOVERY_CC) -DPIOS_NOR_V2 -DPIOS_USB_INSTALL -I$(RECOVERY_OUT) -nostdlib -fuse-ld=lld \
		-Wl,-T,boot/vita/recovery/probe.ld,--gc-sections $^ boot/vita/recovery/recovery.c \
		boot/vita/recovery/install.c boot/vita/stage.c boot/vita/nor.c boot/ab.c crypto/monocypher.c -o $(RECOVERY_OUT)/install.elf
	llvm-objcopy -O binary $(RECOVERY_OUT)/install.elf $(RECOVERY_OUT)/install.bin

.PHONY: check-pios-usb
check-pios-usb: check-vita-recovery-readonly build/libpios-ab.so
	$(PY) tests/pios_usb.py

# Separate USB builds for phones whose installed layout replaced the factory tables.
.PHONY: usb-v2 usb-probe-v2
build-usb-v2/profile.inc build-probe-v2/profile.inc: tools/vita_profile.py $(VITA_BACKUP)/leitura1.bin $(VITA_BACKUP)/leitura2.bin
	mkdir -p $(@D)
	python3 -B tools/vita_profile.py $@ "$(VITA_BACKUP)"
usb-v2: pan-deps build/pack_reloc build-usb-v2/profile.inc build-usb-v2/camera.inc
	install -D build/pack_reloc build-usb-v2/pack_reloc
	$(MAKE) -C build-usb-v2 $(ARM_FLAGS) PAN=1 VITA_V2=1 all
	python3 tools/check_ram.py build-usb-v2/pios.bin build-usb-v2/arm/pios.elf
build-usb-v2/camera.inc build-probe-v2/camera.inc $(V2_OUT)/camera.inc: tools/vita_camera_profile.py $(VITA_BACKUP)/leitura1.bin $(VITA_BACKUP)/leitura2.bin
	mkdir -p $(@D)
	python3 -B tools/vita_camera_profile.py $@ "$(VITA_BACKUP)"
usb-probe-v2: build/pack_reloc build-probe-v2/profile.inc build-probe-v2/camera.inc
	$(MAKE) -C build-probe-v2 $(filter-out -f ../arch/arm/Makefile,$(ARM_FLAGS)) VITA_V2=1 -f ../boot/vita/diagnostic.mk all

.PHONY: check-fm
check-fm: | build
	$(CC) -std=c99 -Wall -Werror tests/fm_survey.c -o build/test-fm
	build/test-fm
	$(PY) tests/fm_console.py

.PHONY: check-media
check-media: check-fm check-camera-probe check-video
	$(CC) -std=c99 -Wall -Werror tests/vita_sensor.c drivers/media/vita_sensor.c -o build/test-sensor
	build/test-sensor

.PHONY: check-camera-probe
check-camera-probe: | build
	$(CC) -std=c99 -Wall -Wextra -Werror tests/vita_camera_probe.c drivers/media/vita_camera_probe.c drivers/media/vita_camera_capture.c drivers/media/vita_sensor.c -o build/test-camera-probe
	build/test-camera-probe
	$(PY) tests/vita_camera_console.py

.PHONY: check-video
check-video: | build
	$(CC) -std=c99 -Wall -Wextra -Werror -Iinclude tests/video_memory.c mm/page.c -o build/test-video-memory
	build/test-video-memory

.PHONY: check-video-arm
check-video-arm: arm
	$(PY) tests/video_device_arm.py
