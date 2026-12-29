# VITA IV · Board, boot, and limitations

## Sources and scope

- Two identical 4 MiB local dumps, verified against `backup/SHA256SUMS`.
  The stock ThreadX/Mocor system uses SCI. PiOS loads into RAM.
- `docs/SC6531E.pdf` identifies the ARM926EJ-S and GSM/GPRS DSP. VITA-specific
  addresses also come from the reverse-vita notes and board tests.
- The LCD, keyboard, power, mailbox, Bluetooth, H4/L2CAP transport, VIV1
  reader, and offline validators were adapted from the experimental pi-os
  project. That project's interface and scheduler are not used here.
- `vendor/fpdoom` contains the local 02-monitor-pc SDK with panel initialization,
  a minimal library, and headers. The tree includes the original license.
  The `num_turn` table includes the terminator. `sys_event`, `_malloc_init`,
  and `malloc` retain their symbols for interception and calls in the emulator.
  The linker script places the stack above the Bluetooth region.
- [spreadtrum_flash](https://github.com/ilyakurdyukov/spreadtrum_flash) is the
  basis of the service tools. BIN defaults to `~/VITA-IV/projetos/02-monitor-pc/bin`
  and FPHELPER to `~/.local/libexec/pi-os/fphelper`. Both can be passed to make.
  The ARM build does not depend on these executables.
- `crypto/monocypher.c` and `.h` come from
  [Monocypher 4.0.2](https://github.com/LoupVaillant/Monocypher/tree/4.0.2/src),
  with licenses in the file headers. The Linux side uses PyNaCl.

## RAM and peripherals

| Range (exclusive end) | Use |
| --- | --- |
| 0x14000000–0x14300000 | Linker range for the image and BSS; heap starts after BSS |
| End of BSS–end of BSS + approximately 512 KiB | malloc arena, including the temporary USB packet |
| End of BSS + approximately 512 KiB–0x14364000 | 4 KiB physical pages for stacks, L2 tables, and USR processes |
| 0x14364000–0x143b0000 | 304 KiB for Bluetooth including the 64 KiB [CM4 extension](experiments/cm4-atlas/net-live/README.md) on PAN builds |
| 0x143b0000–0x143c0000 | 64 KiB ARM stack |
| 0x143c0000–0x14400000 | Outside the arena, including the MMU table near the top (0x143fc000) |
| 0x00400000–0x00800000 | Per-process virtual address space (code at 0x00400000, stack at the top) |

This is the map of the experimental load, not Mocor's reservations.
The display uses two physical 128×160 RGB565 buffers, each 40,960 bytes.
The code rotates the view to 160×128. The panel's commercial identity is
still uncertain. The physical matrix has 19 keys; the red key is separate.
The table at offset `0x905fc` in the dump contains codes `0x04` and `0x05`
for the arrows, `0x0d` for the center key, `0x08` and `0x09` for the upper
keys, and `0x01` for call. The photo guides the emulator's keypad layout.
The physical function of `0x2b` remains unconfirmed. In PiOS, a short
press of the red key cancels editing. Holding it for three seconds and
releasing it requests shutdown. Read [battery telemetry](battery.md) with
`battery` or `cat /proc/battery`. PiOS supports [PCM playback](audio.md)
and [local opt-in microphone capture](microphone.md), without simultaneous
local analog playback/capture. It does not yet offer FM, camera, or standalone
boot. The phone's FM receiver does not
provide a bidirectional IP link.

## Terminal path

The SDK initializes the board and calls `init/main.c`. Linux sends a VIV1
packet once, with a CRC, a private VBT1 payload, the adapter address, and a
random 32-byte key. The loader uses temporary storage in `/dev/shm`.
The provisioning USB link and PC must be trusted. CRC detects accidental
corruption; it does not authenticate the boot.

The VITA initiates Classic Bluetooth L2CAP on PSM 0x1003. Each request has
a little-endian 64-bit sequence number, ciphertext, and a 16-byte tag.
XChaCha20-Poly1305 uses a 24-byte nonce consisting of the sequence number,
direction 0 or 1, and fifteen zero bytes. The response repeats the sequence
number. The receiver rejects old sequence numbers and invalid tags. A
session keeps its key and counter across reconnects. Losing the bridge
requires rebooting. Never reuse `live.bin`. There is no forward secrecy
or protection against radio unavailability. The protocol has not been audited.

The Bluetooth callback copies incoming packets into a 32-entry FIFO. The cooperative
`remoted` task verifies authentication and calls the interpreter with the
remote session ID. The response goes only to the transport. The physical
keyboard uses a separate input path, and the LCD history belongs exclusively
to the local console. The names `tty1` and `remote` are identifiers for the
`tty` command. There is no devpts, termios, process group, or POSIX PTY support.
A legacy shared terminal coexists with per-client private sessions.

The local socket at `~/.local/state/pios/console.sock` accepts the Linux
user. The bridge resolves allowed destinations in `tools/bridge.py`.
`PIOS_IFACE` restricts curl to one interface. The phone does not assemble IP
packets. The FIFO allows concurrent requests from different processes, with a
30-second timeout for ordinary network work.
The `/tmp` volume uses a private SD session or the sparse FAT12 fallback.
`/proc/version`,
`/proc/uptime`, `/proc/tasks`, `/proc/net`, `/proc/meminfo`, and
`/proc/kmsg` are virtual reads. Each terminal starts a user-mode `sh` process
on its first command. The line goes into the tty queue, and the shell reads
it using `SYS_READ`. Every command uses descriptor and service system calls:
`SYS_OPEN`/`SYS_READ`/`SYS_WRITE`/`SYS_LSEEK`/`SYS_GETDENTS` for file access;
`SYS_CHDIR`/`SYS_GETCWD`/`SYS_MKDIR`/`SYS_UNLINK`/`SYS_RMDIR`/
`SYS_UTIME`/`SYS_MOVE`/`SYS_MOUNT`/`SYS_UMOUNT` for directories and metadata;
`SYS_LIGHT`/`SYS_TASK`/`SYS_NET`/`SYS_SHUTDOWN`/`SYS_KLOG`/
`SYS_PROCS`/`SYS_JOB`/`SYS_FSLOG` for small privileged services; and
`SYS_SPAWN`/`SYS_WAIT` to run ARM executables. The utilities share one ELF in
`/bin`, but run in a child process. There is no `SYS_SHELL` bridge:
syscall 15 returns `ENOSYS`. The process owns its working directory;
`cd` calls `SYS_CHDIR`, and Tab completion looks up the tty's `sh` through
`proc_shell_cwd`. If the embedded shell ELF fails to load, the kernel logs
`proc shell failed` and returns `ENOMEM`.

## User-mode processes

- Each process uses the fixed virtual address range `0x00400000–0x00800000`
  with 4 KiB pages and its own L2 table. Code is read-only; data, BSS, and the
  stack are writable. The initial stack is at the top of the range.
  Page metadata grows dynamically as mappings are created, with no fixed
  per-process page quota. The available RAM and swap, metadata heap, and the
  4 MiB user virtual window constrain mappings. The initial stack uses 1 to 8
  pages. Four coarse L2 tables share one physical page; L2 frames and kernel
  stacks come from the physical page pool.
- Custom vectors in `arch/arm/trap.s` handle SWI/SVC, prefetch abort, data
  abort, undefined instructions, and IRQ. Timer 0 generates a preemption IRQ
  with a load value of 328. The scheduler switches the TTB via
  `mmu_switch_user` when it chooses another process. Aborts and undefined
  instructions in USR become `SIGSEGV`/`SIGILL`. `SIGKILL` cannot be
  caught. `SYS_SIGACTION` installs handlers, and the Thumb `SYS_SIGRETURN`
  restorer returns from them. `SIGINT`, `SIGTERM`, and other unhandled
  signals terminate the process with status `128 + signal`.
- System calls in `include/pios/proc.h`: `exit`, `yield`, `getpid`, `write`,
  `kill`, `sigaction`, `sigreturn`, `read`, `open`, `close`, `pipe`,
  `spawn`, `wait`, `exec`, `tty`, `chdir`, `getcwd`, `lseek`,
  `getdents`, `mkdir`, `unlink`, `rmdir`, `utime`, `move`, `mount`,
  `umount`, `light`, `task`, `net`, `shutdown`, `klog`, `procs`,
  `job`, and `fslog`. Syscall 15, formerly the `SYS_SHELL` bridge, returns
  `-ENOSYS`. The kernel checks user pointers against the process's mapped pages
  before copying and returns `-EFAULT` rather than accessing kernel memory
  directly. A blocking syscall puts the process in `PROC_BLOCKED` and is
  retried when an event arrives. If a caught signal arrives while the process
  waits, the syscall returns `-EINTR` and the handler runs.
- Per-process descriptors 0, 1, and 2 refer to the process's tty console.
  FAT files use a shared table of 16 open files, with up to 16 descriptors
  per process. Directories (`O_DIRECTORY` with `SYS_GETDENTS`) and virtual
  `/proc/*` reads have their own reference-counted tables. Pipes use up to
  8 single-page buffers (4 KiB each) and count readers and writers to decide
  whether to block or return `-EAGAIN`, `-EPIPE`, or EOF. There is no
  `fork`: `spawn` inherits the descriptor table and working directory.
  `exec` preserves descriptors and the working directory but only replaces
  the image after validating the ELF. Closing a descriptor or terminating a
  process releases resources as applicable: pages, TTB/L2, files, directories,
  and pipes. `wait` reaps the zombie and releases its kernel stack.
- The loader accepts little-endian ARM ELF32 (`ET_EXEC`, `EM_ARM`) with up
  to 16 `PT_LOAD` segments. It verifies `filesz <= memsz`, bounds, and a
  mapped entry point, zeros BSS, and loads from the embedded blob or a FAT
  path (`/tmp`, `/sd`, `/internal`, `/stock`). The shell and the system
  multicall ELF are separate. The loader copies bounded arguments to the
  new stack; see [the argument ABI](apps.md#argument-abi). There is no
  environment vector, dynamic linking, `brk`, `mmap`, or Linux/POSIX ABI.
- Current limitations: drivers and network tasks remain cooperative kernel
  tasks, accessible only through small service syscalls that do not support
  arbitrary execution. There is no devpts, termios, process group, PTY,
  descriptor duplication (`dup`), or multiple remote sessions. FAT remains
  synchronous and unjournaled. The loader, descriptors, shell, and `top`
  were exercised in Unicorn. Mode switching, the MMU, vectors, and Timer 0
  still need dedicated physical VITA testing.

## What has been tested

Unicorn runs the ARM binary from the kernel functions, with simulated events,
time, LCD output, and transport. The LCD uses Noto Sans Mono Medium in 6×12
cells with 16 coverage levels. `tools/font.py` generates the table using
Pillow. The window redraws text from ARM calls at higher resolution. F2
shows the RGB565 framebuffer directly. The controller test separately
executes portions of the dump. These tests do not exercise a complete reset,
RF, the panel registers, or real USB.

### Physical VITA test on December 17, 2026

Image size: 87,348 bytes. SHA-256:
`85c89f6642a2312b9ce4cf69f724d9f59a8369038b68caecbc08fd85e011f8fc`.
The first attempt returned `ffffffff`. After reconnecting with 1 held down,
USB confirmed SPRD3 and 0x65620001. The LCD reported ID 0x7c89f0 without a
commercial identifier. `proc_init` returned, and the Bluetooth controller
was ready in 247 ms. The bridge logged the L2CAP link and received authenticated
responses.

- `procs` showed remote `sh` PID 1 and local `sh` PID 2. The former advanced
  from 2 to 37 ticks. The counter increments on an acknowledged Timer 0 IRQ.
  System calls and processes exercised USR/SVC, vectors, and mappings. Direct
  reads of DACR, TTB, L1/L2, and vectors, an isolation fault test, and
  timing and preemption measurements under load remain to be done.
- The remote session ran `mkdir`, `touch`, `write`, `cat`, `cp`, `mv`, `rm`,
  and `rmdir` successfully in `/tmp`. A second `touch` preserved the file's
  contents. The test directory was removed. Nothing was written to NOR or the
  card.
- `ping` to the bridge returned in 435 ms, including polling. Linux
  performed the loopback ICMP test. `get example` returned HTML in
  `/tmp/http` (the former singleton; results now return to the foreground app), using HTTPS at the bridge and L2CAP to the device. This does
  not demonstrate GPRS on the phone.
- Check the panel and keyboard visually, and verify reconnection and
  shutdown in separate tests. An `ENOENT` in the local log means the command
  was not recognized.

Unicorn results for this session:

- `tests/proc.py` passed 10 ARM tests: two processes at the same virtual
  address using `yield`; MMU isolation with Data Abort, `SIGSEGV`, and
  `-EFAULT`; timer IRQ preemption; `SIGINT`/`SIGKILL`;
  `sigaction`/`sigreturn`; FAT descriptors with
  `O_CREAT`/`O_TRUNC`/`O_APPEND`/`O_EXCL`; `EBADF`/`EINVAL`/`ENOENT`
  errors; pipe cleanup after `EFAULT`; a blocking pipe inherited by a child;
  `spawn`/`wait`/`exec` of an ELF in `/tmp`; invalid `exec` preserving the
  previous image; and a caught signal interrupting a blocking `SYS_READ`
  with `-EINTR`.
- `tests/check.py` passed 24 ARM tests, including the `sh` process appearing
  in `procs` on the remote tty, no `proc shell fallback` in `dmesg`, and
  `run /tmp/missing.elf` returning `ENOENT` from the user-mode shell.
- `tests/disks.py` passed 8 tests on disposable images, covering
  `run /sd/app.elf`, propagation of `cd /sd` to the process, invalid and
  missing ELF files, and FAT persistence. `make check-storage` and
  `make preview` also passed.
- `make check` builds the native binary and verifies the local SHA-256
  checksums. The shell ELF in the blob was 5,092 bytes. The ARM binary
  measured 78,524 bytes of text and 336,112 bytes of BSS in the last build
  of this session. These tests and measurements do not constitute physical
  validation.

The reverse-vita `rede/modem-sim.md` analysis points to 16 tasks in the
first GSM group and another 8 for the second SIM, SIM base 0x89000000 with IRQ
17, and DSP IRQ 21. It does not establish a usable AT port. DSP initialization,
calibration, Layer 1, network registration, SIM authentication, and a GPRS data
context are still missing. PiOS sends no commands to the internal modem.

## Storage

The volatile `/internal` copy-on-write overlay allocates RAM pages only
after changes, instead of reserving 77 KiB at boot. It still never writes
internal NOR. Changes vanish when PiOS reboots.

The stack uses [FatFs R0.16](../vendor/fatfs/README.md). The SDIO and NV
indexing drivers were adapted from the pi-os tests. `fs/block.c` exposes
separate volumes and bounds-checks every operation. The kernel never formats
the card or NOR flash. The emulator window creates a private image only when
the file does not already exist. The native test uses an existing image
specified by `PIOS_SD_IMAGE`. Do not open it from two instances.

The default temporary volume is a new session under the PiOS-owned
`/sd/tmp` container when the card passes the mount and FAT checks.
PiOS compares mirrored FAT sectors on access while the temporary volume is
pinned. This is not a replacement for an offline filesystem check.
Only [verified expired sessions](temporary-sessions.md) can be reclaimed. Without an eligible card, `/tmp` is FAT12
with a 128 KiB logical size backed by on-demand 4 KiB page-pool allocations.
Data-only pages are reclaimed when all their FAT entries become free.
The virtual root stays protected whichever backend is active.

On the device, `drivers/mmc/media.c` verifies each sector write by reading it
back. The controller uses a 4 KiB aligned DMA buffer. Cluster data can
use two through eight sectors per CMD18/CMD25 transfer, with a block
count, Auto CMD12 and CMD13 programming check. Single sectors and FAT
metadata retain CMD17/CMD24. A failed write is never replayed.
An error stops access
until the volume is unmounted. Copies use a temporary file and publish via
rename. FAT is not transactional; a reset or power loss during a write can
leave a temporary file or inconsistencies. Process descriptors use the same
FatFs. Opening `/stock` for writing fails with `-EROFS`. The loop is
cooperative. Mounting can take up to 3 seconds, and a transfer can delay keypad
input and remote responses.

The 4 MiB flash holds firmware and board configuration as well as filesystem
records. The NV reader verifies the layout and checksums of active items
0xb54 through 0xbed. The 154 logical sectors of 512 bytes include the BPB,
one FAT, the root directory, and 120 data clusters. Only 53 sectors are
available in this dump. `/internal` first checks for altered sectors in
RAM, then falls back to the stock reader. There is no NOR write path.
The NV controller needs to be reconstructed and bench-tested before enabling
persistence.

FAT timestamps use Linux local time synchronized through the authenticated
link and the kernel counter. The bridge updates the value every minute.
Timestamps are unavailable before synchronization or after 24 hours without
an update.

## Diagnostics

The kernel keeps 64 events in RAM and lists the most recent first. Physical SD
logs include err, step, cmd, and why as defined in `drivers/mmc/sd_ro.h` and
`drivers/mmc/sd_ro.c`. An emulated disk error reports the operation and LBA.
`EIO` can also indicate missing NV data. `ENODEV` means an unavailable
volume, `ENOTFAT` an incompatible format, `EROFS` write protection, `EEXIST`
an existing destination that cannot be overwritten, and `EBUSY` a busy
resource. The emulator watches the ARM `log_commit` call and mirrors events
to Linux. `emulator.log` and `bridge.log` are in `~/.local/state/pios/log`,
rotating at 128 KiB with up to three copies per application. Do not log file
contents, keystrokes, packets, addresses, or user names.

### Physical reload and interactive terminal on December 17, 2026

The new RAM boot used an 88,072-byte image with SHA-256
`7759ccb7b698054c00028d50c33d6407ad0a6d4f57b0d1b895c549edbed80325`.
The L2CAP link recovered after USB reconnection. In an Arch pseudoterminal, a
`vita` session showed the remote tty, two `top` samples at 7,109 and 8,127 ms
of uptime, two bridge pongs at 757 and 813 ms, `pwd`, and `exit`. Ctrl+C
stopped each update and kept the session open. The client controls repetition
on Arch; tty1 controls it on ARM. The latter was tested with keyboard events
in Unicorn. The physical key combination still needs confirmation.

### Volume and disconnect diagnostics

`SYS_DISKS` (36) provides `df`, `df -h`, and `lsblk`. Capacities come from
`media_open`, the identified NV volume, and the RAM disk. The first `df`
forces a FAT cluster count after the card is mounted. Later calls use FatFs's
cached count. On ARM, the initial FAT32 scan reads one sector per scheduler
pass. This was tested with a 64 MiB Unicorn image and an external integrity
check.

After the 17:58 boot, the bridge logged `TimeoutError` at 18:00:46. The
available log does not distinguish between radio loss and a stall on the
device or client. The following version separates Unix client failures from
L2CAP failures and waits up to 9 seconds for a reply. The device closes ACL
after replying to the L2CAP close request or after 20 seconds without service
traffic. The session key and counters survive reconnection. Interrupted
commands are not resent. The controller test in `tests/channel.c` uses a
simulated mailbox.

### Bluetooth controls

Use `bt status` on the Vita or through a live remote connection. It reports
the link state, paging attempts, last HCI disconnect reason, receive idle time
and longest gap between radio polls. These values are from the current boot.
The Arch log classifies timed-out requests by their kind and send/receive
phase, without recording commands or payloads.

The following commands must be entered on the Vita keypad, so they still
work when the Arch terminal is offline:

- `bt reconnect`: request a fresh connection to the Arch peer provisioned
  at boot. The request is asynchronous; check `bt status` for the result.
- `bt pause`: disconnect and stop automatically connecting to that peer.
- `bt resume`: resume the automatic connection attempt after a pause.

Pausing the connection is not a radio power switch. A reconnect or pause
ends remote sessions on the old link; open new ones after reconnection.

### Physical storage and reconnection test

The first 89,600-byte image mounted the FAT32 card. The synchronous `df`
count exceeded the bridge's 9-second limit. The ARM log recorded the drop at
22,501 ms, HCI disconnect reason 22, and a new link at 27,215 ms. The bridge
confirmed reauthentication without reboot. The next `ping` took 453 ms and the
second `df` took 77 ms. This demonstrates a cause of a timeout without
attributing the earlier drop to the SD card. The count found 15,489,024 usable
512-byte sectors, 120 of them in use. The test did not write to the media.

### FAT32 recovery over the stock USB connection

On this Vita IV, the original firmware's USB mass-storage mode timed out on
120 KiB requests. Reducing the Arch block device's request limit to 16 KiB
let `fsck.fat -n -v` complete on the unmounted microSD partition. It found
two intact but different FAT copies and a dirty flag. After backing up the
accessible files, an interactive repair used the first FAT and cleared the
dirty flag without formatting. A second read-only check found neither
problem. This verifies the filesystem check on Arch, not writes from PiOS.

### Recurrence after stock firmware initialization (2026-12-23)

Before repair, both 7,745,024-byte FAT copies were saved from the unmounted
7.4 GiB microSD via stock UDisk. The BPB declared two mirrored FATs
(ExtFlags 0); the two reserved entries and clean/error flags matched.
Only 13 entries, clusters 12–24 in the first FAT sector, differed:
FAT1 contained end-of-chain markers, while FAT2 marked them free. The
remaining sectors were identical. The root directory identified clusters
12–18 as the stock-created Photos, Audio, Video, Ebook, vCard, Others and
Alarm directories, and cluster 19 as RUNNING_NV_INFO.txt. This is evidence
of unmirrored stock-created allocations, not a corrupt session.conf or a
mere dirty flag. The exact stock routine responsible is not yet established.

The read-only check chose FAT1, identified the free-count discrepancy
(1,931,835 recorded versus 1,931,822 actual) and found 546 files. After
owner approval, offline fsck.fat repaired the mirrored copies and free
count; a second read-only check returned exit 0, with the same 546 files
and 4,306 allocated clusters. No format or PiOS kernel change was used.
The FAT guard remains necessary; do not bypass it or automatically select
a copy when a new mismatch has not been independently validated.

### Incremental FAT32 scan and CPU accounting

The 89,992-byte image completed the physical VITA scan between 6,601 and
20,130 ms of uptime. L2CAP responded to status queries during the scan. The
verification `ping` took 357 ms.

`SYS_CPU` (37) reads the SDK's millisecond counter on each process switch and
at query time. It accumulates the interval against the previous process.
The calculation includes synchronous system calls and may include I/O wait.
The remaining share includes polling. It does not measure cycles, idle time,
or load average. Unsigned subtraction handles counter wraparound. The first
sample, intervals under 100 ms or over one hour, and reused slots cannot
produce a percentage per PID without a valid baseline. The client queries
`top`, `cpu`, `procs`, and `ps` sequentially, so the tables are not atomic.

### Optional userspace swap

Choose either tier, or enable both:
- `swapon ram 128K` uses compressed RAM only; it does not require a card.
- `swapon /sd/PIOS.SWP 8M` uses the chosen file on writable FAT microSD.
  PiOS creates it on demand, or reuses its own swap files. Existing unrelated
  files are left untouched.
- `swapon --show` lists the enabled tiers, path and usage. `swapoff` or
  `swapoff -a` disables both. Disable swap before resizing an active tier.

Sizes use KiB by default; `K`/`KB`/`KiB` and `M`/`MB`/`MiB` ignore case. They must be multiples
of 4 KiB, at most 256 KiB of compressed RAM and 8 MiB of microSD backing.
If both are selected, the kernel tries compressed RAM first. The SD limit
is a ceiling, not a guarantee of free card space. The internal NOR is not
used. The `top` RAM line shows total usable, used and available. It
accounts for the heap and managed pages, including pages actually allocated
by the sparse RAM-backed `/tmp`. An empty RAM-backed `/tmp` does not reserve
128 KiB. Hardware and boot reservations are excluded. PiOS has no reclaimable
file cache in this calculation, so available equals free.
On the Vita, T/U/A abbreviate total/used/available. VRAM and Swap SD
appear on separate lines only while their tiers are enabled. The machine-readable `swapon status` reports in order:
uncompressed data in RAM, RAM occupied, RAM limit, SD occupied and SD limit.

Only inactive user pages may be evicted on allocation pressure. A missing
page is restored before userspace or a kernel copy touches it. The kernel,
LCD and Bluetooth reservations are not pageable. Swap limits are not extra
physical RAM, and do not lift the per-process address space/page limit.
Heavy use of the microSD can hurt responsiveness.

The ARM board can submit an entire swap page asynchronously when its
eight sectors are already allocated and contiguous. FatFs follows the
pinned file chain without extending it. The block layer still checks FAT
mirrors. One read buffer and one write buffer (4 KiB each) keep DMA
independent of process lifetime. A verified write releases its staging
buffer. On failure, the pending page remains readable in RAM and new
SD eviction stops. The scheduler polls completion and wakes blocked
allocators and faulting tasks. File growth, fragmented pages, kernel
copies and contention for the single controller can still block.

Use `cat /proc/sdio` for cumulative request counts, sectors, multi-block
requests, elapsed milliseconds, worst latency and errors since boot.
Write time includes readback. Time includes scheduler delay until the
driver observes completion. The swap line counts asynchronous read
and write submissions, completion failures and forced waits. Ordinary
Unicorn disk images bypass the hardware driver. Their SDIO counts are
zero unless a test explicitly models the controller.

Use `swapoff` before removing or exporting the card. It can return
`ENOMEM` when not enough physical frames are free; close apps and retry.
Do not remove the card with swap active. Swap contents are not persistent
process state; an interrupted boot does not resume from them.
The selected SD file grows on demand and is pinned while SD swap is
active. It is not encrypted: page contents can remain readable on the card
after disabling swap. Activation and subsequent writes check key FAT
consistency markers, but do not replace an offline filesystem check.

### Persistent Arch USB queue

The user service `pios-usb.service` runs the RAM-only Vita loader and
Bluetooth bridge. On Arch, stage a compiled image with `make queue-usb`,
or run `sh tools/queue-usb.sh path/to/pios.bin --direct`. This atomically replaces
the next image without interrupting the running Vita or restarting the
service. Every load uses a private snapshot of the queued image.

`make queue-usb` stages the default PAN image at `build/pios.bin`.
`make usb-image` optionally prepares `build/pios-usb.bin`; to stage it, run
`sh tools/queue-usb.sh build/pios-usb.bin --direct`. The script copies its input unchanged. For USB-only
provisioning, save a JSON object in `~/.config/pios/repository.json` (or
under `XDG_CONFIG_HOME`) with `url`, `public_key` (64 hex digits from a
trusted source) and optional `min_serial` (default 1). Only the public
key belongs here. Without this file the compiled settings apply. An
inconsistent build or conflicting configuration stops the queue update.
The native simulator and legacy compatibility tests use `build-legacy/`.
The full network emulator uses the isolated `build-pan-test/` image.

With the Vita powered off, hold **1** while reconnecting USB. The service
retries an initial handshake error up to three total attempts for the same
attachment, then waits for another unplug/replug. A partial boot is not
retried against the same USB attachment. A successful boot keeps the
Bluetooth bridge active while waiting for a subsequent USB connection.
A service started with a device already attached waits for a fresh
connection rather than touching a device that may be in normal mode.

Follow the service with `journalctl --user -u pios-usb -f`.

### BR/EDR flow control and throughput

The SC6531E datasheet section 1.2.4 lists Bluetooth 2.1 + EDR. At startup
PiOS requests HCI Read Local Supported Features and Read Buffer Size.
It requests the peer features on the connected ACL. Only Number Of
Completed Packets events matching that handle release ACL credits.
The mailbox length word can stay latched. A completed last ACL with
no outstanding packets releases its mailbox even in that case. Command
traffic retains pacing. The 480-byte receive MTU fits a single 500-byte
mailbox with H4, ACL and L2CAP headers. The TX path still uses 240 bytes.
The chip's ACL buffer length does not establish its over-the-air packet type.

On the connected Arch host, use the following commands.

```sh
python3 tools/bt_bench.py --info
python3 tools/bt_bench.py --window 12 --payload 448 --bytes 65536
```

The local diagnostic uses the same-UID bridge socket and measures one
bounded stream at a time. It occupies the bridge during the sample.
A random Arch payload is prepared before timing. Elapsed time includes
encryption, transport, ARM decryption and cumulative acknowledgments.
No file is created on the phone. The receiver checks tags and contiguous
offsets. An interrupted run must be restarted. `decrypt_ms` sums coarse
millisecond samples around authenticated decryption. Use `--ack N` for a
different cumulative interval or `--apply` with the default interval to
select the tested window and payload for this connection. Reconnect resets
these settings. The standalone `speedtest` still measures the separate
32 KiB package installation path.

In `--info`, bit 4 of local and peer means a successful features query.
Bits 0, 1, 2 and 3 indicate EDR ACL 2 Mb/s, 3 Mb/s, three slots and five
slots respectively. `early` counts ACL handoffs before the old 15 ms gap.
`stalls` counts credit timeouts. `clear` indicates that an empty mailbox
word was observed on the fast path.

### Investigating a Bluetooth disconnect

Run `dmesg -b` on tty1 after an HCI disconnect. Page zero shows the
disconnect sample. Use `dmesg -b 1` through `dmesg -b 19` to go back in
time, roughly one second per page. The latest incident survives a reconnect
in RAM and is lost at reboot. An empty report means no sample is available.
The Arch bridge copies these records into its rotating bridge.log after
reauthentication. A host timeout alone does not produce a phone snapshot.

The timestamp uses the board timer in milliseconds. Compare differences
between samples, since the timer can wrap and has a different origin from
kernel uptime. `idle` measures time since receive or connection, `gap` the
largest interval between Bluetooth polls, and `max` the longest measured
scheduler callback in that interval, including wait time. RX, TX and ACL
completions are cumulative counters. `queued` is software backlog and
`flight` compares outstanding ACL packets with the credit limit.
These measurements help distinguish a scheduler stall from a stalled link.
A timeout code by itself cannot identify the cause.


### Diagnosing an unexpected top exit

On the Vita, `dmesg` displays kernel records, including generic process
faults. A reboot clears the RAM ring. On Arch, use
`tail -F "${XDG_STATE_HOME:-$HOME/.local/state}/pios/log/console.log"` to follow
remote monitor errors, alongside `bridge.log` for link events. The client
retains the last complete frame and retries a rejected sample. A closed
connection is logged with the failed probe and error type; logs omit
terminal contents. The file rotates at 128 KiB.
