# SC6531E reset build

Experimental, with a separate factory USB tool. The normal build, USB queue and
host A/B directory remain separate. Building never deploys an image. A factory
flash failure can remove the only working boot path. Keep the two original
NOR reads and recovery tooling off the device.

## Build

Run from PiOS with the board dumps, fphelper, PAN sources, Clang/LLD and
Unicorn dependencies present. The SDK's SC6531E SMC implementation and
the board's private Bluetooth image are required. Never redistribute the
resulting binaries or any 4 MiB fixture.

```sh
make check-vita-reset
```

This creates a test-only loader under build-vita/test with a public test
key. It cannot authorize production firmware. For an offline private
fixture, use a dedicated NOR signing key, separate from USB A/B and pkg.
Create it once if absent and retain a private backup.

```sh
umask 077
D="$HOME/.local/state/pios/nor"
mkdir -p "$D"
make boot-ab
# First setup only
python3 tools/boot_ab.py keygen "$D/seed" "$D/pub"
make vita-loader vita-kernel AB_PUBLIC="$D/pub"
python3 tools/vita_nor.py build-vita/offline.img --release 1 --seed "$D/seed"
```

The composer checks the two matching original dumps, the board digest,
the erased loader gap, the signing key and the confirmed slot. It creates
a new regular file exclusively. It never opens a block device for flashing.
Always use a fresh output name. No fixture is submitted to the USB queue.

## Packed NOR releases

Run `make vita-kernel` with liblz4 installed on the build host. Sign
`build-vita/zImage` for SD, pkg or first-install NOR images. Keep the raw
`pios.bin` for address-based debugging and emulation. USB RAM builds retain
their own format. The linker and packer retain the existing VITA4AB1 envelope,
two independent slots, three state pages and 1,046,928-byte payload limit.

Each build prints raw and stored sizes, including per-block headers, with
a machine-readable copy in `nor-size.json`. The report separates exact
linked ranges for controller data, CM4 worker, wolfCrypt text, shell and
utilities. The remainder includes other code, shared constants, padding and
relocation data. BSS and runtime heap use are outside the slot budget.

The loader authenticates the entire self-extracting payload before jumping
to 0x14000000. The ARM926 stub copies itself and its independent LZ4 blocks
to [0x14180000,0x14280000), uses a temporary stack below 0x14360000 and
expands at most 1.5 MiB back to the kernel base. The previous loader stage,
CM4 area and boot handoff remain intact. The code drains writes and
invalidates the instruction cache before each jump. Malformed lengths or
offsets stop the trial before kernel entry. The existing watchdog and
unconfirmed trial marker govern recovery. Controller bytes reappear at
their original address and still pass through the CM4 integrity checks.
No persistent shared firmware dependency or extra runtime allocation is
introduced. The expanded image still has to fit RAM.

Run `make check-vita-reset check-nor-builtins check-nor-coreutils check-boot-ab`.
The coreutils test needs the sibling application source. The reset fixture
uses a test key and emulated peripherals. It checks the full expanded kernel
against pios.bin, confirmation and rollback. It cannot measure physical
boot latency, radio operation or real watchdog timing.

## Private image map

| NOR offset, end exclusive | Purpose |
| --- | --- |
| 0x000000–0x100000 | Stock prefix including ps and part of DRPS 1. Only the reset destination at 0x24–0x28 changes. |
| 0x100000–0x200000 | Signed A, confirmed in the initial fixture |
| 0x200000–0x300000 | Signed B, erased initially |
| 0x300000–0x381000 | Remaining stock DRPS 1, IMAG, directory records and padding |
| 0x381000–0x3a8000 | Loader budget in an erased gap, before fixed NV |
| 0x3a8000–0x400000 | Fixed and running NV, unchanged |

For an offline sector inventory run
`python3 tools/nor_map.py READ1 READ2 --stock ORIGINAL`.
Two matching physical readbacks of release 6 showed a 46,484-byte loader
with 108 KiB of whole erased sectors left inside its reservation. Another
36 KiB were erased inside NV. Neither is available to the slot allocator.
The 516 KiB above B matched the original bytes. The original IMAG stream
ends at 0x380c90. The purpose of 20 bytes at 0x380ca4 remains unknown.
The prefix contains boot structures and is unsafe to reclaim wholesale.
Those readbacks predate later kernel updates.

All other original bytes remain unchanged. The two slots replace stock
compressed resources. Booting the old firmware would require restoring the
original contents, not just restoring its reset vector. A/B is kernel
recovery only. It cannot repair a broken loader, bad remap or dead flash.

The reset path assumes ROM reaches the low external-memory vector with
the original mapping. It masks interrupts and copies cold code to IRAM
at 0x40004000. The cold code selects the remap, sets the clock, SMC and
ADI, checks two pSRAM locations and copies the verifier to 0x14280000.
The SMC profiles handle IDs 6 and 13. Unrecognized IDs halt before the
trial phase. The stage loads a signed kernel at 0x14000000. The kernel
entry uses the existing ARM stack, MMU, board pin scan, panel, keyboard,
PMU and scheduler paths. Only the NOR build omits USB argument retrieval,
the SDK's USB console and live.bin. The CM4 firmware is in the signed
kernel. The first 40 bytes at 0x143b0000 carry slot, release and verification key
at the low end of the boot stack. The stack must not reach those words.

## Trial and update policy

SFC CS0 requires EF4016 twice, SR2 02 and matching mapped,
normal and fast reads at five offsets. A readable SFDP must report 4 MiB,
3-byte addressing support, 4 KiB erase opcode 20h and 256-byte pages.
Two all-ones SFDP signatures permit the legacy profile only with the
PiOS reset vector and loader address. The profile assumes the same
geometry. JEDEC alone cannot identify the revision. Require SR1 zero
except on the legacy profile, where 38h is also accepted. See below
for the temporary protection change on bank A.
The controller sends at most 32 bytes per transaction. Physical partial
page programming limits, timing, SFC mode and write protection still
need to be checked against the actual NOR. The RAM recovery entry vita_install accepts an exact-read
callback, rejects erasure of the confirmed slot and commits last.
It is exercised by a test reader. The running OS has no flash update
syscall or physical recovery transport bound to this entry.

The loader records the trial before transfer, arms a 60-second ADI
watchdog and passes control to the kernel. The kernel waits for at
least three seconds and the owning user-mode service supervisor's
request loop before writing and checking the confirmation page and
stopping the watchdog. No network lease is required. An unconfirmed
trial is skipped on the next reset. If there is no confirmed image
the loader halts. The kernel confirmation page is written with IRQ and
FIQ masked. All flash mutation code must execute from RAM.

## First boot and entropy

The card must already have a private rolling seed containing 32 bytes
from a trusted OS random source to start PAN. On a mounted, checked
test card one can provision it once without overwriting an existing file.
Run this from the checkout so it selects the [active system layout](system-layout.md).

```sh
PYTHONPATH=tools python3 - /path/to/mounted/card <<'PY'
import os, pathlib, secrets, sys
root = pathlib.Path(sys.argv[1])
if not root.is_mount() or not (root/'etc').is_dir():
    raise SystemExit('expected a mounted PiOS card')
from syscfg_schema import provision_paths
path = provision_paths(root)['seed']
path.parent.mkdir(parents=True, exist_ok=True)
os.umask(0o077)
with path.open('xb') as f:
    f.write(secrets.token_bytes(32))
    f.flush()
    os.fsync(f.fileno())
PY
```

The kernel advances the seed and reads it back before giving the other
half of the BLAKE2b output to PAN. On an absent, invalid or unwritable
seed, networking stays offline and local startup continues. There is no
hardware entropy source or protection against a cloned or rolled-back SD
card. Re-provision fresh randomness after restoring a snapshot. The
development card was not provisioned during these offline tests.

## Evidence and remaining hardware work

The ARM926 Unicorn tests start at address zero and execute the real
loader. They model flash register responses, both SMC IDs and ADI
transactions. They check an unsupported geometry, signed installation,
readback, rollback on an injected second reset, and the real kernel's
_start through entry_main. The confirmation routine is called separately.
The simulated watchdog registers do not measure time or cause a physical
reset. The test does not boot the full scheduler or prove PMU, radio,
keypad, SD or screen behavior after cold power-on.

Before deployment, verify ROM entry and USB recovery independently,
probe the actual NOR read-only from RAM and measure watchdog behavior.
Confirm no instruction fetches or other masters use flash during writes.
Test erase, program, reset interruption and recovery on replaceable
hardware before modifying the original device. Verify that the original
board tables are still sufficient and the card seed advances across boots.

Sources in the workspace include the board dumps, reverse-vita/boot,
SC6531E manual sections 5.13 and 10, fpdoom/init_sc6531e.h, sfc.c and
syscode.c. The board-specific ADI watchdog base follows the SDK and
earlier PMU observations.

## USB RAM diagnostics

Run `make check-vita-probe` to exercise the ARM command filter in Unicorn.
With the USB watcher stopped and the handset unplugged, the isolated
`tools/vita_probe.py --bin "$BIN" --watchdog` uses the same FDL upload as
the regular loader. BIN points to the directory containing spd_dump,
nor_fdl1.bin and servidor. The standalone probe has no OS or power-key
handler and stops in RAM if the watchdog is omitted or fails. For normal
read-only inspection use `make vita-probe-os` and load
`build-probe-os/pios.bin` via tools/boot.py --direct with the usual
fphelper, backup and bin arguments. That variant continues into PAN PiOS
with normal microSD access and never runs the watchdog experiment.
Neither target replaces the USB boot queue.

On the VITA IV after FDL1, the initial probe observed chip 0x65620001,
map 3, SMC ID register 0x609, AHB +0xb4 0x08080808 and NOR words
0xe59ff01c and 0x000869cc at offsets 0 and 36. The first SFC status
request timed out before JEDEC identification. The ADI control read
0x000e. The counter decreased by 0x28000 every five seconds to 0x0000000d
at 60 seconds. The USB connection closed immediately and 1782:4d00
enumerated again two seconds later. The panel stayed dark. This is
consistent with watchdog reset, but does not establish cold boot, a
successful retry from NOR or physical A/B rollback.

The second RAM run started with SFC_IEN=0 and SFC_STATUS=2. Enabling
CS0 completion during each command and restoring the mask afterwards
yielded JEDEC ef4016 twice and SR1 38 (hex). SFDP offset zero returned
ffffffff. This does not establish the exact NOR revision or prove a lack
of SFDP support. The probe continued into PiOS and USB reported BT=1.
The current driver treats valid SFDP and the specific all-ones legacy
profile separately. See the protection experiment below.

The extended probe reads SR2 (35h) and compares mapped words at offsets
0 and 36 with normal (03h) and fast (0Bh) reads. Fast and SFDP (5Ah)
queries compare a four-byte address/dummy transfer with independent
three-byte address and one-byte dummy transfers. A matching fast read
checks framing but cannot prove SFDP support. The probe logs raw status
without changing protection. See the current legacy profile above.

### Physical extended probe

The second diagnostic variant returned EF4016 twice, SR1=38 and SR2=02
(hex). Mapped, 03h and both 0Bh reads agreed at offsets 0 and 0x24
(e59ff01c and 000869cc). Both SFDP layouts returned ffffffff. USB
confirmed PiOS boot and BT=1. The separate PMU-BOOT diagnostic logged
STOP error=1 writes=0. The normal USB watcher resumed.

If the part implements the W25Q32FV protection table (Winbond section
7, CMP=0), SEC/TB/BP2/BP1/BP0 = 0/1/1/1/0 protects 0 through 0x1fffff,
including the loader and slot A. Slot B alone cannot provide alternating
updates. Treat this as a hypothesis until the actual revision and
protection semantics are established. No status change or write tested.

## Factory transport and recovery

Use tools/vita_install.py with PyUSB, libusb and the normal boot tool
dependencies. Use an exclusive USB session with both watchers stopped.
The adapter is tools/debug/loader.py from LoS-OS commit
8a52e5c2b30cf97ffe56cc4b6369149be2fe0c06. Supply it with --adapter,
and point --uniflash to the Luxferre UniFlash directory containing
unicmd.py and fdls/sc6531efm_generic_0x{40004000,14000000}_fdl{1,2}.bin
respectively. The adapter and those three inputs are hash pinned.
Every action needs a fresh --out directory. Even backup and verify run
the proprietary FDL2, which may change status registers. Disconnect other
Spreadtrum devices and remove the microSD before booting the vendor ROM.

* backup saves before.bin and compares a second independent full dump.
* install checks --image and --sha256 against local loader, kernel,
  production public key, signed A, empty B and the original board dump.
  It requires a live stock match below 0x3a8000 and preserves the current
  remainder. The final bytes and digest are saved separately as expected.bin.
* verify checks the exact expected.bin and its own SHA256, without sending
  another image. A mismatch or interrupted transfer must be investigated.
* restore accepts an original before.bin and its SHA256 only when the live
  factory tail still matches. It requires a working BootROM and FDL path.

Both write modes transfer 4 MiB once, save after.bin and require full
equality before requesting reset. A factory write has no A/B protection.
Power failure can destroy the reset vector. A successful readback cannot
establish that the flash status allows subsequent PiOS updates.

## Online updates on a confirmed NOR boot

The first upgrade from a kernel without SYS_BOOTCTL still uses the SD
bootstrap below. Once running a compatible kernel, use a signed repository
with a kernel entry and the resident manager or standalone pkg 1.3.0+.

```sh
pkg -Syu
bootctl status
reboot
bootctl list
```

Install 12.0.0 and pkg 1.4.0 before moving to component versions.
Keep this transition catalog available to older clients. Releases through 12
use the original integer IDs. After 12.0.0, pass MAJOR.MINOR.PATCH to
`tools/boot_ab.py sign`. Bit 31 marks component versions, followed by
15 major bits and 8 each for minor and patch. The loader compares these as
unsigned integers. The catalog accepts up to nine characters. Use patch
increments for fixes (12.0.1) and minor increments for features (12.1.0).
The publisher takes the signed image and public boot key via add-kernel.
The on-device updater requires a healthy SD-backed temporary volume.
Keep the legacy update.ab path empty. The two mechanisms are independent.
The running kernel stays in RAM. After the HTTP transfer, a kernel worker
holds the unpublished SD file even if the terminal goes away. Check
bootctl status after reconnecting. A failed application update skips the
kernel. Earlier application changes survive a kernel rollback.

The worker authenticates the running slot and incoming image, including
the catalog digest and the signed release. It erases the inactive slot
backwards, programs it, reads back the header and hashes the payload from
NOR before writing the commit page. The scheduler runs between 4 KiB
sector erases and 512-byte programming calls. Interrupts are masked during
each controller operation. This can still cause pauses. The updater checks
battery presence, valid ADC and charger fault flags. On battery alone it
requires an estimate above 10%. With external power the new policy requires
a ready charger and terminal voltage within the factory calibration span
(3600–4200 mV). This is a conservative software policy. Terminal voltage
under charge does not establish remaining capacity. The displayed estimate
stays unknown. A failed check aborts the operation.

The running kernel controls installation. On releases 9–11, disconnect
external power before invoking the update and keep it disconnected until
verification finishes. The driver only estimates charge off the charger.
Check `battery` for a numeric `estimated_pct` above 10 before updating.
With external power, the VITA reported `estimated_pct=unknown` and
returned `EAGAIN` after downloading the kernel, before erasing the slot.
Already updated apps stay installed. Retry just `pkg -S kernel` after
checking power and the synchronized catalog. Normal power commands are
blocked while busy. A reboot drains storage and requests a watchdog reset.

The star in bootctl output identifies the running kernel. Slot labels
report flash markers. The loader authenticates the selected payload at
boot and keeps its existing single trial and automatic fallback policy.

**Manual rollback changes NOR immediately.** With a pending trial,
`bootctl rollback` consumes the attempt. With two confirmed slots, it
first authenticates the other image and then erases the last sector of
the running slot, including its commit marker. The installed loader has
no separate preference record. This operation leaves only the previous
kernel bootable until a new installation. Reboot to switch. The command
refuses a missing or damaged fallback. No online write or short watchdog
reboot has been validated on hardware yet.

## Updating an installed system via SD bootstrap

Sign build-vita/zImage with the NOR seed and an increasing release via
tools/boot_ab.py sign SEED RELEASE build-vita/zImage update.ab.
On 12.1+, stage the signed file under a temporary name and rename it to
/boot/update.ab only after verifying a complete transfer. Over PAN the SFTP
export intentionally excludes /boot; if needed upload a new, uniquely named
file on /sd and use the authenticated shell to move it. The preferred online
route remains pkg (no loose file). 12.0 and older accept only /sd/update.ab.
Keep the private signing seed on the host.

On a confirmed NOR boot, before radio startup, the kernel claims
/boot/update.ab as /boot/update.run (or the legacy /sd/update.ab in place).
If both inboxes have requests or either already has a claim, the new
kernel preserves all files and does not flash. It validates the running signed bank,
checks flash policy, streams the signed update twice and commits the
inactive bank after mapped readback. See dmesg for the result. Retain
update.run for diagnosis, then explicitly remove it before staging
another package. The next reset attempts the trial. A failed attempt
does not automatically reinstall the file. USB RAM boots ignore it.
The SD read callback and the real flash write timing still require
device testing. Host installer tests use a fake transport. ARM tests
use modeled SFC/ADI and inject the update source at the read callback.

### Physical backup, 2026-12-27

UniFlash FDL1 and FDL2 completed two identical 4 MiB dumps in backup
mode. The archived SHA256 is
2812075f272dcfb30b52f9cb8993dee8e7e7bb6d07e358544d821bfb7243f758.
Compared with the original baseline, all 134590 changed bytes were in
the tail starting at 0x3a8000. A local merge preserved that tail byte
for byte. No firmware write was requested. After FDL reset and the next
RAM probe, EF4016, SR1 38h, SR2 02h and both all-ones SFDP responses
were unchanged. This does not show the status during FDL execution.
USB PiOS reported BT=1. At that checkpoint the driver
rejected SR1 38h for both banks. Neither
physical rollback nor a successful restore has been established.

### Isolated volatile protection experiment

`make check-sr-trial` builds build-sr-trial/pios.bin and runs the trial
entry in ARM emulation, including a rejected change, missing restoration
and board mismatches. This target is distinct from the read-only probe
and normal USB queue. Loading it can change the protection registers.
It checks the original VITA IV vector, EF4016 twice and status 0238 twice
(SR2 in the high byte). The intended transition is 0238 to 0234 and
back to 0238. See Winbond W25Q32FV, memory protection table CMP=0
and Write Status Register, including the legacy two-byte format.
Only the volatile status enable is used. No erase, page program or
ordinary write enable is part of the experiment. The final state is
read twice before continuing. A failed final check halts in RAM.
The experiment cannot prove the protection boundaries or endurance of
the installed part. Never infer successful programming from status alone.

The physical trial on the original firmware layout reported
`before=0238 temporary=0234 final=0238 rc=0` and continued to PiOS
with BT=1. No array erase or program was issued. This measured immediate
status readback, without a power-loss experiment.

For an installed legacy-profile PiOS layout, bank B writes keep 0238.
Bank A erase and program callbacks use the same volatile status helper
as the trial. Each callback checks both status registers, requests 0234
and verifies it before any ordinary write enable. Cleanup waits for
idle and clears WEL before attempting restoration. If the chip remains
busy, the controller times out or the restore is rejected, restoration
cannot be guaranteed. The operation fails and further mutations through
that driver instance are disabled until reprobe. A fresh probe rejects
0234. Status bits alone cannot establish the actual writable range.

ARM tests model both directions of installation, trial and rollback,
including denied status transitions, failed restoration and a program
timeout with WEL still set. These tests do not establish physical
programming, erase granularity, endurance, or recovery.

### Fixed-address sector test

`make check-sector-trial` compiles a separate USB RAM image under
build-sector-trial and runs it against disposable simulated flash.
Loading this image on hardware writes real NOR. Keep it out of the
normal boot queue. It does not install or replace a kernel.

The only program command targets 32 bytes at offset 0x393000. The only
erase command targets that same 4 KiB sector. All three board backups
had an erased 64 KiB block at 0x390000. The test checks the stock vector,
EF4016, SR1=38h and SR2=02h, checks that block through the mapping and
reads the entire target sector through CS0 before programming. It checks
the exact pattern and the remaining erased bytes before issuing erase.
After erase it verifies every sector word and compares full-array
BLAKE2b-256 digests across cache invalidations. No status write is issued.
An all-ones block cannot establish a maximum erase extent, since erasing
a neighboring blank sector would make no observable difference.

Codes -11 through -16 identify preflight mapping, identity or status
failures. -2 and -3 indicate block or sector guard failures. Codes -4
through -8 stop in RAM after an attempted mutation. Preserve the log
and inspect read-only before taking any further action. Do not blindly
repeat an uncertain operation. For the USB host, --server-timeout 150
allows hashing time while leaving the ordinary boot default unchanged.

The first physical attempt exited in preflight before WREN. The single
error code did not isolate which check failed. The next image saved and
restored all twelve SFC command words and three type descriptors as well
as the mode and interrupt mask around every transaction. It also separated
preflight errors. On the VITA, scratch rc=0 confirmed program readback,
erase readback and matching full mapping digests. Both BLAKE2b-256 values
were 901258cacbe505cb6e6066ad718100367a8625c0768525f5c5c0bd41d5f2a6bf.
The previous USB backup hashes to a90a473e73b9ad6a4a33e85056107c6ed3741e615a220bc8614487c4007e9609
with the same algorithm. The difference predates the program command.
Its location and cause are unknown. Take a new live backup before any
installation and retain the stock comparison and factory-tail guard.
PiOS booted in RAM with BT=1. No bank, reset vector or loader was installed.

### NOR logo and optional local trial decision

The kernel reports the slot from the loader handoff and checks its release
against the slot header. A missing or inconsistent handoff reports unknown.
The NOR stage now displays the same PiOS logo via a bounded, VITA-IV-specific
PIO initialization before NOR inspection and signature verification. The
kernel retains that panel frame only when the recent bootloader handoff,
board/panel mode and backlight match; otherwise it performs full normal
initialization. A display failure never blocks the signed boot. There is no
normal splash timer. Regenerate the checked-in alpha mask with
`python3 tools/boot_logo.py` (Pillow and rsvg-convert).

Build a separate interactive preview with a fresh output directory:

```
make vita-kernel VITA_OUT=build-preview-nor CFLAGS_NOR='-DPIOS_NOR_BOOT -DPIOS_TRIAL_APPROVAL'
uv run --no-project --with unicorn python -B tests/boot_logo.py
```

Only a trial in this optional build asks for local approval. Press and
release OK within 30 seconds to continue boot. The ordinary supervisor
health check still has to succeed before the slot is confirmed. Star or
timeout requests a reset before mounting the card. The loader skips the
unconfirmed trial on reset. The hardware watchdog remains armed throughout
the decision. Normal releases and confirmed boots never wait for a key.


### Early splash and fast signed startup, 2026-12-27

The loader uses the verified VITA IV panel ID 0x7c89f0, shared ST7735S profile
and exact existing PiOS logo pixels. It lights the panel once the frame
is sent. Timeout or unknown panel falls back to secure startup. The kernel
conservatively keeps the splash until it replaces the frame with provisioning
output. The bounded metadata-first selector verifies only the chosen confirmed
payload in RAM, using word-aligned copy and a signed manifest; a newer trial
still validates a confirmed fallback first and then its own signed RAM payload.

On the physical handset, two RAM-only FDL1 probes measured splash 259/260 ms.
With the same confirmed B5 payload (1,031,976 B), the previous full A/B
inspection, byte copy and RAM hash took 15,593 + 3,076 + 4,821 ms.
The new path measured metadata 10 ms, signature 146 ms, word copy 923 ms
and RAM hash 4,825 ms; total 5,904 ms. One signature, one copy, one hash,
zero attempted persistent writes. These phases start after FDL1 initializes
the board; they are not wall-clock power-button or cold-boot measurements.

The owner requested direct deployment. Release 6 was signed without changing
the production key; the live 4 MiB NOR was read twice before constructing the
candidate. Only inactive A (pending release 6, not confirmed in advance)
and reserved loader bytes changed. B5 confirmed and every factory/NV byte
were preserved. The 46,484-byte loader and 1,032,488-byte kernel produce
a 1,032,600-byte signed bundle. A private pre-write backup was retained.
The single transfer ended with FDL2 0xA4; a separate read-only connection
read the same 4 MiB candidate twice, SHA256
dfd6c8e861ec5dc29455d07b94e0fa6619b09f4e50f269d48a01c485356c69ca.
No reset or repeated flash was sent. The ARM model using the actual signed
A6/B5 payloads validated the A6 trial and B5 rollback after an unconfirmed trial.

The first battery-powered trial with the card physically booted A and
reported splash 260 ms, metadata 9 ms, two signatures 291 ms, two copies
1,846 ms, two hashes 9,653 ms, stage to handoff 12,068 ms.
An authenticated PAN SSH session read desktop framebuffer open at 4,017 ms
and boot handoff confirmed at 4,306 ms (kernel timestamps), plus SD/swap
and Bluetooth link. The trial needs both full payload checks; ordinary confirmed
boot needs only one. The stage interval excludes ROM/cold initialization.

The 13 ARM reset/NOR regressions cover exact logo RGB565 pixels before the
first SFC command, fail-open wrong panel, signed trial/rollback and flash
policy. The kernel's keep-splash predicate passes the valid handoff and
14 negative/stale/mismatch cases. `make check-vita-reset` runs the ARM suites.
Only the explicit signed boot/recovery flow accesses NOR; normal logo drawing
does not write persistent storage.

### Optional blue read-only recovery screen

For diagnostic NOR readback without proprietary FDL2 or a normal
PiOS boot, see [vita-recovery-readonly.md](vita-recovery-readonly.md).
The physically tested FDL1 RAM agent provides a blue progress display
and two CRC/SHA256-checked full reads. It has no flash/SD writing or
reset operation. Keep the existing factory writer separate.

### Selection failure

If selection cannot find a verified stable slot, the watchdog cannot be
stopped, or the rollback does not return the verified fallback, the loader
reports the corresponding error on a panel with successful splash setup.
The screen directs the owner to the ROM USB recovery procedure. It does
not initiate a transfer or attempt repairs. On a missing or failed panel
the loader halts without retrying display initialization.

The error renderer and glyphs execute from the mapped NOR section after
the copied stage. Normal boot does not draw an error frame or wait for
input. The cold stage copies four sequential words per iteration. The
linker pads the stage to a multiple of 16 bytes.

### Measuring from power press

Run `python3 tools/boot_time.py` on the host. Press Enter at the power key
press, first visible logo, and first visible desktop frame. Alternatively
supply two cumulative stopwatch readings in seconds with
`--laps LOGO DESKTOP`. Human reaction time affects these readings.
Optionally pass `--log FILE` with the same run's early `dmesg --all`
output. Framebuffer open precedes the first visible desktop frame.
Keep the loader and kernel clock intervals separate from wall time.
