# PiOS · VITA IV

Experimental C kernel for the Multilaser VITA IV, based on the SC6531E
ARM926EJ-S. It boots in RAM into a 26-column, 10-line terminal. The source
tree follows Linux conventions. The shell runs in user mode from an embedded
ARM ELF, with one process per terminal. Commands use descriptor and service
system calls instead of calling a privileged interpreter. Per-process MMU
mappings, SVC/SWI, timer IRQ preemption, signals, console/FAT/pipe/directory
descriptors, virtual `/proc`, ELF loading, and spawn/wait/exec have been
exercised in Unicorn ARM emulation. Drivers and cooperative tasks remain in
the kernel. The physical VITA booted in RAM and responded over Bluetooth.
PiOS does not implement a POSIX or Linux ABI.

## Try it on Arch Linux

```sh
make emulator
```

Press F2 to switch between the window's antialiased font and the ARM RGB565
framebuffer.

The emulator runs the ARM binary from the build. Press 2 through 9 repeatedly
to cycle through letters. Wait 700 ms to enter another letter using the same
key. Use 0 for space, 1 for period, slash, or hyphen, * to delete, and # to
submit. Click a pane or press Tab to direct PC keyboard input. The green border
marks the active session. Enter submits the line. Phone keys always go to the
local session. Restart discards RAM contents.

- ↑ and ↓ walk through the last 16 commands in the current session. Scroll
  down to the bottom to recover your draft. Hold ↑ or ↓ to repeat.
- Hold OK for 600 ms on tty1 to enter or leave edit mode, where ↑ moves the
  cursor left and ↓ moves it right. The prompt reads `Edit   ^ left   v right`.
  On the PC keyboard, ← and → move the cursor directly in either terminal.
- In the local terminal, press Scroll (upper-left key or F1), then use ↑ or ↓
  to read up to 64 previous lines. Hold either arrow to scroll continuously.
  OK returns to the prompt.
- The green key acts as Tab at the cursor in tty1. Type `tou` and press green
  for `touch `. In `cat /proc/ve`, it completes `/proc/version`. If several
  entries match, it shows suggestions and completes the common prefix.
  Completion scans directories with up to 256 entries.
- Hold the green key (Tab) for 600 ms in tty1 to enable a `Ctrl` prefix for the
  next key (`Ctrl ^home vend *word 0clr`): ↑/↓ move to the start/end; `4`/`6` skip a word; `*` or Delete
  erase the previous word; `0` or Scroll clear the screen; and `#` deletes up
  to the cursor. On the PC keyboard, `Home`, `End`, and `Ctrl` with `A`, `E`,
  `C`, `K`, `L`, `U`, `W`, `Backspace`, `←`, or `→` work in both terminals.
- A short press of OK or # submits the line. The upper-right key deletes the
  character before the cursor. A short press of the red key cancels the line.
  Hold it for three seconds and release to request shutdown.

## SSH over a shared Bluetooth internet connection

The optional `make pan` image runs an SSH server and IPv4 networking on the
VITA. Use [the PAN guide](Documentation/pan.md) for microSD setup, boot,
testing and limitations. Physical Bluetooth tethering is pending validation.

## Direct Bluetooth login (development)

With BlueZ and libsodium installed, run `make install-vita`. Prepare the mounted
microSD with `vita --init-card MOUNTPOINT`, then use `make boot-direct` with
exclusive USB access. Read the address from `bt status` on the VITA and use
`vita --bt ADDRESS`. See [direct login](Documentation/terminals.md#direct-bluetooth-login)
for storage, authentication, test coverage and limitations.

## Connect from an Arch terminal

Run `make install-vita` on Arch to install the native Linux client in
`~/.local/bin`. With the Bluetooth bridge running, enter `vita` in your
terminal. Use `make console` to run from this tree or `vita --emu` for the
emulator. The ARM shell provides history, arrow keys, command and path
completion, and foreground job control. Use Ctrl+D on an empty line to
exit. The bridge still runs on Linux. Older bridges and images use a
limited command mode and print a warning.

See [terminal setup](Documentation/terminals.md) for the optional
`ssh vita` configuration through Arch and [the ARM shell
guide](Documentation/sessions.md) for PTYs, signals and pipelines.

`top` refreshes once per second and ranks processes by CPU usage. `ping` and `ping HOST` repeat at intervals of at
least one second, waiting for the previous response. On the VITA, hold the
green key for 600 ms, release it, and press 2 (C) to interrupt. A short press of
the red key also interrupts. A request already sent may finish on the bridge.
For scripts, use `vita --once top` or `vita --once ping`; each returns the command output.

## Device, emulator and per-tab terminals

Run `tty` in the left pane to see `tty1`; the right pane shows private tabs.
Each `vita` on Arch (or `make emu-console` against Unicorn) gets a
**separate ARM shell**, named `pts1`, `pts2`, and so on, as RAM allows. `exit`, Ctrl+D, or closing
the tab releases that shell and its children. One-off queries also release
their terminal, e.g. `vita --emu --once ps`.
[Terminal lifecycle, limits and compatibility](Documentation/terminals.md).

The `remoted` service receives commands in the background. Each pane keeps its
own input and output. Files and device settings are shared. Administrative
commands such as `light`, `stop lcd`, and `shutdown` affect the entire device.
The remote session has the same privileges as the local one. The emulator
allows one instance per Linux user and passes messages through the encrypted
protocol in memory.

Opening a private terminal creates a user-mode `sh` immediately; the two
permanent panes start theirs on first use. `procs`
shows the PID, PPID, state, terminal, ticks, and process name. `ps` in a PTY or pipeline lists user processes. The older
message view lists cooperative kernel tasks. See `cat /proc/tasks`. Commands normally run a real user process from PATH
(default `/bin`); use `./APP` or an explicit path for local programs. `run PATH
[ARG...]` retains its exit-status report and its legacy CWD-first lookup for
bare names. The child inherits descriptors and the working directory.
See [the application guide](Documentation/apps.md) for the argument ABI.

### Reading top and lsblk

The PTY runs the ARM monitor and the disk applets on the VITA. In `lsblk`, RM
indicates removable media, and RO reports the PiOS driver's write protection.
The card's physical write protection is not checked. TYPE identifies the
volume's backing storage, and FSTYPE comes from `mount`. The two NV views share
the same storage. PiOS does not assign major or minor device numbers.

In `top`, the first sample establishes the baseline. From the second sample,
%CPU measures the fraction of the interval for which a process was scheduled,
including time spent in its system calls. CPU(ms) is the total since creation.
KiB counts mapped user pages. TICKS counts Timer 0 interrupts. Time outside
processes includes the kernel loop, radio, and drivers. The kernel polls and
does not measure idle time. `cpu` queries the counters directly. Each terminal
has its own measurement window. Unicorn does not report physical CPU time. A
dash means the value is unavailable.

### Commands to try

```sh
uname
ps
procs
free
write /tmp/note first test
cat /tmp/note
ls
rm note
light 45
stop net
start net
net
get example
```

The authenticated Arch gateway fetches an allowed HTTPS endpoint and returns up
to 96 printable ASCII bytes to the request's owning process. `get ip` queries
api.ipify.org; `gsm status` queries NetworkManager on Arch. There is no internal
GSM modem driver yet. Requests print their results in the foreground; Ctrl+C
cancels that command. Each terminal can run one foreground independently.
See [job control and redirection](Documentation/sessions.md) for `&`,
Ctrl+Z, `jobs`, `fg`, `bg`, `kill`, `wait`, `disown` and `nohup`.

The syscall supports three tickets per process. Normal network requests are
FIFO and expire after 30 seconds. Late or duplicate replies cannot complete a
different request; process exit clears its tickets. Update the ARM image and
host tools together so the authenticated foreground controls match.

### Command help and storage

Use `COMMAND --help` and `COMMAND --version` in either ARM terminal.
Short forms are `-h` and `-V`. Use `ls --help` and `df --help` because
`ls` accepts a path and `df -h` prints human-readable sizes.

- [file](Documentation/file.md) identifies a directory or samples file
  contents. Try `file /bin/sh` or `file -b /proc/version`.
- [fstab](Documentation/fstab.md) maps `/etc/fstab` to `/sd/etc/fstab`.
  Use `mount -a` for the temporary filesystem and `swapon -a` for swap.
  Boot reads the table automatically. Check the result with `swapon --show`.
  Programs and swapped memory do not resume across boots.

### Applications

`ls /bin` lists the bundled shell, real system applets, and installed packages.
Run `make app-catalog` on Arch. Then try these commands in PiOS.

```sh
pkg -h
pkg -Sl
pkg -S hello
pkg -Q
hello --version
pkg -R hello
```

[Package operations and versions](Documentation/pkg.md) covers both the
development catalog above and signed HTTP packages. Signed catalogs and
installed packages survive reboot on a checked microSD with SD-backed
`/tmp`. Use `pkg -Sy` for the first sync or to refresh. Query installed
versions offline with `pkg -Q`.

[Application inventory and package guide](Documentation/apps.md).

For authenticated Arch-to-VITA throughput without filesystem writes, run
`python3 tools/bt_bench.py --info` and then
`python3 tools/bt_bench.py --window 16 --payload 448 --bytes 262144`
on Arch. The bridge serves the benchmark exclusively for the duration
of that sample. See [Bluetooth diagnostics](Documentation/vita-iv.md#bredr-flow-control-and-throughput).

For end-to-end package installation timing, publish the standalone apps with
`make -C apps/speedtest publish` on Arch, then use `pkg install speedtest`
and `speedtest` on PiOS. See [measurement modes](Documentation/apps.md#standalone-bridge-benchmark).

## Build and test

Install GNU Make, Clang, LLD, llvm-nm, llvm-objcopy, llvm-size, cc, Python 3,
uv, curl, iputils, and dosfstools. uv obtains Unicorn, PyNaCl, and pygame-ce.
The window uses Noto fonts. The firmware tests use fphelper with the
spreadtrum_flash LZMA implementation.

| Command | Result |
| --- | --- |
| `make` | `build/pios.bin`, `build/arm/pios.elf`, and the native `build/pios` |
| `make sim` | Native shell without peripherals, stepping on each command |
| `make preview` | Window screenshot at `build/emulator.png` |
| `make check-preview` | Validate private ARM shells in the emulator tabs |
| `make check` | Build, SHA-256 of local dumps, ARM integration and process/MMU tests, and native checks |
| `make check-proc` | ARM vectors, SVC/USR, MMU, timer IRQ, signals, descriptors, pipes, and ELF in Unicorn |
| `make check-storage` | Emulated SDIO, NV, FatFs, persistence, faults, and fsck on disposable images |
| `make logs` | Recent logs from the Linux applications |
| `make check-firmware` | Decompression and Bluetooth handshake emulation without accessing the phone |
| `make check-internet` | Live GET to example.com and loopback ICMP through Linux |

## Boot the physical device in RAM

See the [board map and protocol](Documentation/vita-iv.md). Boot uses local
RAM-loading binaries and requires exclusive USB access. Keep the older monitor
separate; it sends a packet incompatible with the new key. With USB free and
the phone disconnected, run `make boot`. Connect the powered-off phone while
holding 1 only when the loader prompts you. The Linux terminal that booted the
device stays open as a Bluetooth bridge. Use `make console` in another terminal
or run `vita --once ps`.

On December 17, 2026, the VITA ran two USR shells, responded over L2CAP, and
performed file operations in `/tmp`. The remote process's tick count advanced.
The MMU registers and permissions, timing, and preemption under load still
need direct verification. Writes to a physical card remain unverified.
`make boot` uses Arch's Python with Bluetooth socket support.

To access it from another machine, if SSH is already configured on Linux, run
`ssh -t user@pc 'cd ~/Projetos/pios && make console'`. SSH terminates on Linux.
The VITA uses L2CAP with its own channel encryption. This project does not
open a TCP port. The bridge requires BlueZ and a Classic Bluetooth adapter.
The load is volatile. The stock firmware remains in NOR flash.

## Storage and diagnostics

- `lsblk` lists the devices and converts their block capacities to binary
  units. The card is `mmcblk0`. A dash under MOUNT means the volume is not yet
  mounted. `ENODEV` indicates unavailable media.
- `df -h` reports usable, used, and free space in binary units. `df` reports
  the same values in 512-byte sectors. It tries to mount the volumes and
  counts clusters. The card's first FAT read can take time. FAT32 is scanned
  in stages, with progress shown on the terminal. Metadata is excluded from
  the usable space.
- `nv-cow` and `nv-ro` are two views of the same NV volume. Do not add their
  capacities. The former includes in-RAM changes; the latter shows original
  data. The 4 MiB flash also holds the firmware, and the internal FAT covers
  only some of it. Free space in the FAT does not guarantee that all sectors
  are readable.

The initial working directory is `/tmp`. Each console keeps a separate
working directory. Use `ls /` to see mount points and `mount` to check their
current status. Accessing a path mounts its volume on demand.

| Path | Backing storage and persistence |
| --- | --- |
| `/sd` | FAT12/16/32 card on the device; persistent 64 MiB FAT32 image at `~/.local/state/pios/microsd.img` in the emulator |
| `/tmp` | Fresh session directory on a checked microSD; sparse 128 KiB FAT12 in RAM if unavailable |
| `/internal` | Original FAT12 with in-RAM sector changes, discarded on reboot |
| `/stock` | Unmodified, read-only original FAT12; missing sectors return `EIO` |
| `/bin` | User-mode shell, system applets, and verified Arch packages backed by the current /tmp volume |
| `/proc` | Kernel-generated data, including tasks, meminfo, and kmsg |

Example for a test image that does not already contain a `trial` directory:

```sh
mount /sd
mkdir /sd/trial
cd /sd/trial
touch note.txt
write note.txt VITA test
cp note.txt copy.txt
mv copy.txt new.txt
cat new.txt
rm new.txt
rm note.txt
cd /
rmdir /sd/trial
umount /tmp
umount /sd
```

At boot PiOS tries to place `/tmp` in a new
`/sd/PIOS-TMP/Txxxxxxx` directory. It refuses a conflicting directory or
card FAT checks that fail. It never formats the card, adopts an unmarked
directory, or deletes previous sessions. Old session files remain on the
card; remove them manually from `/sd/PIOS-TMP` when no longer needed.
While mounted, writes to the reserved card path go through `/tmp`, and
the physical session directories under `/sd/PIOS-TMP` are read-only.
`mount` shows the current backing directory. `mount /tmp sd` retries
explicitly, provided the RAM fallback is empty and has no open files.
`umount /tmp` returns to sparse RAM after open card handles and transfers
are closed. Detach it before `umount /sd`. A later card I/O fault does not
silently switch an already mounted temporary volume. The sparse fallback's
128 KiB is filesystem capacity, not reserved memory; `top` counts the RAM
pages it actually allocates.

- `touch NAME` creates an empty file. If it already exists, the command
  preserves its contents and updates its FAT modification timestamp, with
  two-second resolution. Without a synchronized clock, new files get a zero
  timestamp and existing files are left unchanged with `ENODATA: clock`.
- `rm NAME` removes a file. Use `rmdir NAME` to remove an empty directory.
  If you get `ENOTEMPTY`, inspect it with `ls NAME` and remove or move each
  entry before trying again.
- `write` creates or replaces text. Double-quote paths that contain spaces.
  The shell accepts up to 111 ASCII characters. Use `cat FILE 184` to resume
  at byte 184 and `ls /sd 10` to skip ten entries. `cat` displays up to 184
  bytes at a time and reports the next offset. It displays non-printable
  bytes as dots, except for newlines.
- `cp` copies complete binary files. Both `cp` and `mv` reject existing
  destinations. To move a directory, stay within the same volume. To copy
  from card to RAM, use `cp`: `mv` refuses to delete a persistent source when
  the destination is volatile. Recursive copy and removal are not supported.
- `/bin/jobs` shows copy progress. Wait for completion before restarting. After a
  card error, unmount with `umount /sd` and check the media.
- `clear` clears only the active terminal. `dmesg` or `logs` displays recent
  kernel events in milliseconds since boot. Use `dmesg N` for earlier events.
  `make logs` queries the emulator and bridge.
- `ping` measures round-trip time to the bridge, including the poll delay.
  `ping 127.0.0.1` tests ICMP on Linux. `ping example.com` asks Linux to send an
  IPv4 ICMP echo. The foreground ping process prints the result.
- `net` reports link status and authenticated counters. `free` reports the
  current allocator's arena. `ps` shows cooperative tasks and their run
  counts. `procs` shows user-mode processes, including `sh`. The native
  simulator uses the Linux process heap; the emulator window uses the ARM heap.
- The entire user-mode shell uses system calls: FAT file descriptors
  (`SYS_OPEN`/`SYS_READ`/`SYS_WRITE`/`SYS_LSEEK`/`SYS_GETDENTS`); directory and
  metadata calls (`SYS_MKDIR`/`SYS_UNLINK`/`SYS_RMDIR`/`SYS_UTIME`/`SYS_MOVE`/
  `SYS_MOUNT`/`SYS_UMOUNT`/`SYS_CHDIR`/`SYS_GETCWD`); small privileged
  services (`SYS_LIGHT`/`SYS_TASK`/`SYS_NET`/`SYS_SHUTDOWN`/`SYS_KLOG`/
  `SYS_PROCS`/`SYS_JOB`/`SYS_FSLOG`); and `run` (`SYS_SPAWN`/`SYS_WAIT`).
  The `SYS_SHELL` bridge was removed, and syscall 15 returns `ENOSYS`.
- `/proc/version`, `/proc/uptime`, `/proc/meminfo`, `/proc/tasks`, `/proc/net`,
  and `/proc/kmsg` are virtual descriptors that preserve their read offsets.
- `top` refreshes a system view showing uptime, memory, processes, and real
  kernel tasks. File operations write a `fs.tty1` or `fs.pts0` entry to
  `dmesg`; unknown commands produce a `sh.*` entry.

### Graphical apps

Run `make app-catalog` on Arch and launch `make emulator`. In PiOS run
`pkg -S sky` followed by `sky` locally or `DISPLAY=:0 sky` remotely. Use the phone's Up and Down keys to move
the sun and OK to exit. See the [display API](Documentation/display.md)
for framebuffer writes, keyboard events and animation ticks.
