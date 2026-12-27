# SC6531E reset build

Experimental, for offline verification. The normal build, USB queue and
host A/B directory remain separate. This is not an installer. A factory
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

## Private image map

| NOR offset, end exclusive | Purpose |
| --- | --- |
| 0x000024–0x000028 | Replacement destination for the existing LDR reset vector |
| 0x100000–0x200000 | Signed A, confirmed in the initial fixture |
| 0x200000–0x300000 | Signed B, erased initially |
| 0x381000–0x3a8000 | Loader budget in an erased gap, before fixed NV |
| 0x3a8000–0x400000 | Fixed and running NV, unchanged |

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
kernel. The first eight bytes at 0x143b0000 carry the slot and release
at the low end of the boot stack. The stack must not reach those words.

## Trial and update policy

SFC CS0 uses bounded polling. Probe requires readable JEDEC ID and
SFDP basic parameters for 4 MiB, 3-byte addressing, 4 KiB erase with
opcode 0x20 and 256-byte pages. Unsupported geometry prevents writes.
The controller sends at most 32 bytes per transaction. Physical partial
page programming limits, timing, SFC mode and write protection still
need to be checked against the actual NOR. Protection bits are never
changed. The RAM recovery entry vita_install accepts an exact-read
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

The card must already have a private /etc/boot.rng containing 32 bytes
from a trusted OS random source to start PAN. On a mounted, checked
test card one can provision it once without overwriting an existing file.

```sh
python3 - /path/to/mounted/card <<'PY'
import os, pathlib, secrets, sys
root = pathlib.Path(sys.argv[1])
if not root.is_mount() or not (root/'etc').is_dir():
    raise SystemExit('expected a mounted PiOS card')
with (root/'etc/boot.rng').open('xb') as f:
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
The reset driver now rejects unexpected SR1 bits even with valid SFDP.
Unicorn reproduces both observations together and separately, checking
that a confirmed bank wins and no write-enable request is issued.

The extended probe reads SR2 (35h) and compares mapped words at offsets
0 and 36 with normal (03h) and fast (0Bh) reads. Fast and SFDP (5Ah)
queries compare a four-byte address/dummy transfer with independent
three-byte address and one-byte dummy transfers. A matching fast read
checks framing but cannot prove SFDP support. The probe logs raw status
without changing protection. The reset loader retains its original SFDP
format and strict status and geometry requirements.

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
