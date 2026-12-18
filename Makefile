BIN ?= $(HOME)/VITA-IV/projetos/02-monitor-pc/bin
FPHELPER ?= $(HOME)/.local/libexec/pi-os/fphelper
PY = uv run --no-project --with unicorn --with pynacl python -B
CORE = mm/heap.c mm/page.c kernel/sched.c kernel/log.c usr/shell.c fs/time.c fs/block.c fs/vfs.c fs/copy.c drivers/mtd/nv.c tools/media.c vendor/fatfs/ff.c vendor/fatfs/ffunicode.c net/remote.c crypto/monocypher.c
FLAGS = -I. -Iinclude -std=c11 -Wall -Wextra -Werror -O2
.PHONY: all arm check check-proc boot verify clean
all: arm build/pios
build:
	mkdir -p build
build/pack_reloc: vendor/fpdoom/pack_reloc/pack_reloc.c | build
	cc -O2 $< -o $@
arm: build/pack_reloc
	$(MAKE) -C build -f ../arch/arm/Makefile SDK=$(CURDIR)/vendor/fpdoom SYSDIR=$(CURDIR)/vendor/fpdoom/fpdoom CHIP=1 CC="clang --target=arm-none-eabi -fuse-ld=lld" OBJCOPY=llvm-objcopy EXTRA_CFLAGS="-DAPP_MEM_RESERVE -idirafter $(CURDIR)/vendor/fpdoom/newlib"
	python3 tools/check_ram.py build/pios.bin build/arm/pios.elf
	llvm-size build/arm/pios.elf
build/pios: $(CORE) tools/sim.c include/pios.h include/pios/storage.h include/pios/layout.h include/pios/proc.h vendor/fatfs/ffconf.h | build
	clang $(FLAGS) $(CORE) tools/sim.c -o $@
verify:
	cd backup && sha256sum -c SHA256SUMS
check: all verify
	clang $(FLAGS) -Ivendor/fpdoom/fpdoom tests/channel.c -o build/test-channel
	build/test-channel
	$(PY) tests/check.py
	$(PY) tests/proc.py
	$(PY) tests/usb_watch.py
check-proc: arm
	$(PY) tests/proc.py -v
boot: arm verify
	uv run --no-project --python /usr/bin/python3 --with unicorn --with pynacl python -B tools/boot.py "$(FPHELPER)" --backup backup --bin "$(BIN)"
clean:
	rm -rf build

.PHONY: console sim
console:
	python3 tools/console.py
sim: build/pios
	./build/pios

.PHONY: emulator preview
emulator: arm
	uv run --no-project --with pygame-ce --with unicorn --with pynacl python -B tools/emulator.py
preview:
	SDL_VIDEODRIVER=dummy PIOS_PREVIEW=1 $(MAKE) emulator

.PHONY: check-firmware
check-firmware: verify arm
	$(PY) tests/check.py --firmware "$(FPHELPER)"

.PHONY: check-internet
check-internet: arm
	$(PY) tests/internet.py

.PHONY: emu-console
emu-console:
	python3 tools/console.py --emu

.PHONY: check-storage
check-storage: arm verify
	sh tests/mmc/run.sh
	sh tests/mtd/check.sh
	uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B tests/disks.py

.PHONY: logs
logs:
	@for log in "$(HOME)/.local/state/pios/log/"*.log; do if test -f "$$log"; then echo "$$log"; tail -n 40 "$$log"; fi; done

.PHONY: queue-usb
queue-usb:
	sh tools/queue-usb.sh build/pios.bin
