BIN ?= $(HOME)/VITA-IV/projetos/02-monitor-pc/bin
FPHELPER ?= $(HOME)/.local/libexec/pi-os/fphelper
PY = uv run --no-project --with unicorn --with pynacl python -B
CORE = mm/heap.c mm/page.c kernel/sched.c kernel/log.c kernel/swap.c usr/shell.c fs/time.c fs/block.c fs/bin.c fs/vfs.c fs/fstab.c fs/copy.c drivers/mtd/nv.c tools/media.c vendor/fatfs/ff.c vendor/fatfs/ffunicode.c net/remote.c net/queue.c net/repository.c net/package.c crypto/monocypher.c
FLAGS = -I. -Iinclude -std=c11 -Wall -Wextra -Werror -O2
.PHONY: all arm check check-proc boot verify clean
all: arm build/pios build/vita
build:
	mkdir -p build
build/pack_reloc: vendor/fpdoom/pack_reloc/pack_reloc.c | build
	cc -O2 $< -o $@
arm: build/pack_reloc
	$(MAKE) -C build -f ../arch/arm/Makefile SDK=$(CURDIR)/vendor/fpdoom SYSDIR=$(CURDIR)/vendor/fpdoom/fpdoom CHIP=1 CC="clang --target=arm-none-eabi -fuse-ld=lld" OBJCOPY=llvm-objcopy EXTRA_CFLAGS="-DAPP_MEM_RESERVE -idirafter $(CURDIR)/vendor/fpdoom/newlib"
	python3 tools/check_ram.py build/pios.bin build/arm/pios.elf
	llvm-size build/arm/pios.elf
build/arm/sh_elf.c build/arm/apps_elf.c: | arm
	@test -s $@
build/pios: build/arm/sh_elf.c build/arm/apps_elf.c usr/applet_help.h include/pios/applets.def $(CORE) tools/sim.c include/pios.h include/pios/bin.h include/pios/net.h include/pios/pkg.h include/pios/storage.h include/pios/layout.h include/pios/proc.h vendor/fatfs/ffconf.h | build
	clang $(FLAGS) $(CORE) build/arm/sh_elf.c build/arm/apps_elf.c tools/sim.c -o $@
verify:
	cd backup && sha256sum -c SHA256SUMS
check: all verify build/hello.elf build/bench.elf build/pkg.elf build/sky.elf build/probe.elf
	clang $(FLAGS) -Ivendor/fpdoom/fpdoom tests/channel.c -o build/test-channel
	build/test-channel
	$(PY) tests/check.py
	$(PY) tests/pkg_cli.py
	$(PY) tests/repository.py
	$(PY) tests/file_cli.py
	$(PY) tests/job_control.py
	$(PY) tests/pty_stream.py
	$(PY) tests/display.py
	$(PY) tests/sessions_abi.py
	$(PY) tests/remote_top.py
	$(PY) tests/console_reconnect.py
	$(PY) tests/terminal_sessions.py
	$(PY) tests/preemption.py
	$(PY) tests/proc.py
	$(PY) tests/usb_watch.py
check-proc: arm
	$(PY) tests/proc.py -v
.PHONY: boot-direct
boot-direct: BOOT_ARGS = --direct --image build/pios-usb.bin
boot-direct: usb-image boot
boot: arm verify
	uv run --no-project --python /usr/bin/python3 --with unicorn --with pynacl python -B tools/boot.py "$(FPHELPER)" --backup backup --bin "$(BIN)" $(BOOT_ARGS)
clean:
	rm -rf build

.PHONY: app-catalog
build/hello.elf: usr/app_hello.c usr/user.h include/pios/proc.h include/pios/bin.h usr/cli.h arch/arm/user.ld | build
	clang --target=arm-none-eabi -fuse-ld=lld -Os -mthumb -march=armv5te -ffreestanding -nostdlib -fno-pie -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -Iinclude -Wl,-T,arch/arm/user.ld -Wl,-e,_start -Wl,--gc-sections -Wl,-z,max-page-size=4096 -Wl,--strip-all $< -o $@
build/bench.elf: usr/app_bench.c usr/user_rt.c usr/user.h usr/env.h include/pios/proc.h include/pios/bin.h usr/cli.h arch/arm/user.ld | build
	clang --target=arm-none-eabi -fuse-ld=lld -Os -mthumb -march=armv5te -ffreestanding -nostdlib -fno-pie -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -Wall -Wextra -Werror -Iinclude -Wl,-T,arch/arm/user.ld -Wl,-e,_start -Wl,--gc-sections -Wl,-z,max-page-size=4096 -Wl,--strip-all usr/app_bench.c usr/user_rt.c -o $@
build/probe.elf: tests/session_app.c include/pios/input.h usr/user_rt.c usr/user.h usr/env.h include/pios/proc.h include/pios/bin.h usr/cli.h include/pios/display.h include/pios/keys.h arch/arm/user.ld | build
	clang --target=arm-none-eabi -fuse-ld=lld -Os -mthumb -march=armv5te -ffreestanding -nostdlib -fno-pie -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -Wall -Wextra -Werror -Iinclude -Iusr -Wl,-T,arch/arm/user.ld -Wl,-e,_start -Wl,--gc-sections -Wl,-z,max-page-size=4096 -Wl,--strip-all tests/session_app.c usr/user_rt.c -o $@
build/sky.elf: usr/app_sky.c usr/graphics.h include/pios/input.h usr/user_rt.c usr/user.h usr/env.h include/pios/proc.h include/pios/bin.h usr/cli.h include/pios/display.h include/pios/keys.h arch/arm/user.ld | build
	clang --target=arm-none-eabi -fuse-ld=lld -Os -mthumb -march=armv5te -ffreestanding -nostdlib -fno-pie -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -Wall -Wextra -Werror -Iinclude -Wl,-T,arch/arm/user.ld -Wl,-e,_start -Wl,--gc-sections -Wl,-z,max-page-size=4096 -Wl,--strip-all usr/app_sky.c usr/user_rt.c -o $@
build/pkg.elf: usr/app_pkg.c usr/pkg_cli.h usr/user_rt.c usr/user.h usr/env.h include/pios/proc.h include/pios/bin.h usr/cli.h arch/arm/user.ld | build
	clang --target=arm-none-eabi -fuse-ld=lld -Os -mthumb -march=armv5te -ffreestanding -nostdlib -fno-pie -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -Wall -Wextra -Werror -Iinclude -Wl,-T,arch/arm/user.ld -Wl,-e,_start -Wl,--gc-sections -Wl,-z,max-page-size=4096 -Wl,--strip-all usr/app_pkg.c usr/user_rt.c -o $@
app-catalog: build/hello.elf build/bench.elf build/pkg.elf build/sky.elf
	python3 tools/packages.py --out build/catalog hello=build/hello.elf bench=build/bench.elf pkg=build/pkg.elf sky=build/sky.elf
.PHONY: console sim
console: build/vita
	build/vita
sim: build/pios
	./build/pios

.PHONY: emulator preview check-preview
emulator: arm
	uv run --no-project --with pygame-ce --with unicorn --with pynacl python -B tools/emulator.py
preview:
	SDL_VIDEODRIVER=dummy PIOS_PREVIEW=1 $(MAKE) emulator
check-preview: arm build/bench.elf
	uv run --no-project --with pygame-ce --with unicorn --with pynacl python -B tests/emulator_tabs.py

.PHONY: check-firmware
check-firmware: verify arm
	$(PY) tests/check.py --firmware "$(FPHELPER)"

.PHONY: check-internet
check-internet: arm
	$(PY) tests/internet.py

.PHONY: emu-console
emu-console: build/vita
	build/vita --emu

.PHONY: check-storage
check-storage: arm verify
	sh tests/mmc/run.sh
	sh tests/mtd/check.sh
	sh tests/swap_store.sh
	uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B tests/fstab.py
	uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B tests/disks.py

.PHONY: logs
logs:
	@for log in "$(HOME)/.local/state/pios/log/"*.log; do if test -f "$$log"; then echo "$$log"; tail -n 40 "$$log"; fi; done

.PHONY: usb-image queue-usb
usb-image: arm
	python3 tools/usb_image.py
queue-usb: usb-image
	sh tools/queue-usb.sh build/pios-usb.bin

build/vita: tools/vita.c tools/vita_bt.h | build
	$(CC) -std=gnu11 -Os -Wall -Wextra -Werror -s $< -o $@ -lbluetooth -lsodium

.PHONY: install-vita
install-vita: build/vita
	install -d "$(HOME)/.local/bin"
	@set -eu; dest="$(HOME)/.local/bin/vita"; tmp=$$(mktemp "$$dest.XXXXXX"); \
	trap 'rm -f "$$tmp"' EXIT; install -m755 build/vita "$$tmp"; mv -fT "$$tmp" "$$dest"

.PHONY: check-direct
check-direct: arm build/vita
	$(CC) -I. -std=gnu11 -O2 -Wall -Wextra -Werror tests/direct.c -o build/test-direct -lbluetooth -lsodium
	uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B tests/direct.py

.PHONY: pan-deps pan check-pan boot-pan
pan-deps:
	python3 tools/pan_deps.py

PAN_ARM = -f ../arch/arm/Makefile PAN=1 SDK=$(CURDIR)/vendor/fpdoom SYSDIR=$(CURDIR)/vendor/fpdoom/fpdoom CHIP=1 CC="clang --target=arm-none-eabi -fuse-ld=lld" OBJCOPY=llvm-objcopy EXTRA_CFLAGS="-DAPP_MEM_RESERVE -idirafter $(CURDIR)/vendor/fpdoom/newlib"
pan: pan-deps build/pack_reloc
	install -D build/pack_reloc build-pan/pack_reloc
	$(MAKE) -C build-pan $(PAN_ARM) all
	python3 tools/check_ram.py build-pan/pios.bin build-pan/arm/pios.elf
	llvm-size build-pan/arm/pios.elf
	wc -c build-pan/pios.bin

boot-pan: pan verify
	uv run --no-project --python /usr/bin/python3 --with unicorn --with pynacl python -B tools/boot.py "$(FPHELPER)" --backup backup --bin "$(BIN)" --direct --image build-pan/pios.bin

check-pan: pan-deps build/pack_reloc
	install -D build/pack_reloc build-pan-test/pack_reloc
	$(MAKE) -C build-pan-test $(PAN_ARM) PAN_TEST=1 all
	$(CC) -Wall -Wextra tests/pan_gateway.c -o build-pan-test/gateway $$(pkg-config --cflags --libs slirp)
	uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B tests/pan_ssh.py

.PHONY: queue-pan
queue-pan: pan
	sh tools/queue-usb.sh build-pan/pios.bin --direct
