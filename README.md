<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="Documentation/boot-logo.svg">
    <img src="Documentation/boot-logo-light.svg" alt="PiOS logo" width="120">
  </picture>
</p>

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

## Try it on Linux

No phone is needed. The emulator works on any Linux distribution with the
dependencies listed under [Build and test](#build-and-test) (developed on Arch).

```sh
make emulator
```

Press F2 to switch between the window's antialiased font and the ARM RGB565
framebuffer.

The emulator runs the ARM handset binary. On the keypad, tap 2–9 to cycle
letters, hold a number to type the digit, tap `#` for navigation, and
press OK to submit. Green completes a word; the right softkey erases.
Click the phone or the SSH terminal to focus it (F6 also switches focus).
With the phone focused, Enter sends OK and F8 acts as SOS/Fn.

See the [physical terminal keymap](Documentation/keypad-console.md) for
navigation, four local VTs, power, locking, and optional PC actions. Boot
shows [init status and the MOTD](Documentation/terminal-boot.md).
Configure your terminal using [shell startup files](Documentation/shell-profiles.md).
System → Sound & haptics controls [PCM playback](Documentation/audio.md),
[local opt-in microphone capture](Documentation/microphone.md), and
[vibration](Documentation/vibrator.md). The microphone is disabled at boot;
enabling permission alone does not start capture.

## SSH over a shared Bluetooth internet connection

The default PiOS image runs an SSH server and IPv4 networking on the
VITA. Use [the PAN guide](Documentation/pan.md) for microSD setup, boot,
testing and limitations. On the PAN build, run `service --status-all` to
list registered services. Use `service sshd status` for server diagnostics.
Local `bt off` and `bt on` control the Bluetooth stack. Changes to service
state apply until reboot. For file transfers on SFTP-enabled images, use
[OpenSSH SFTP or modern scp](Documentation/pan.md#file-transfer-over-ssh).

See the [December 19 development and validation notes](Documentation/experiments/2026-12-19.md)
for display, emulator, package, and transfer changes.

## Connect to the emulator

Run `make emulator` to open the LCD, keypad and embedded terminal.
The terminal automatically opens an OpenSSH session once the virtual
network is ready; click the terminal or LCD to change keyboard focus.
For a separate external terminal, run `make emu-console`. OpenSSH verifies
the host key pinned for that emulator instance. `make emulator SSH_PORT=2223`
selects another loopback port (the default is 2222). The preview window and
guest ARM run independently, so the window can redraw and accept UI events
while OpenSSH is negotiating. The phone pane scales with the window.
For a reusable virtual card, pass `SSH_CARD=/absolute/path/to/card.img`
with a 16 MiB FAT image; the emulator uses a disposable copy.

On the physical VITA, use `ssh root@VITA_IP` after `net` shows the PAN
address. The emulator does not need the physical VITA or its credentials.
Both SSH paths use the ARM shell, including history, foreground job control,
and separate process groups. `exit` or Ctrl+D closes the session.

## Device, emulator and per-tab terminals

Run `tty` locally to see `tty1`. Each SSH connection opens a separate ARM
shell (`pts1`, `pts2` and so on), within available RAM and network resources.
On a PTY, `top` refreshes once a second and `q` exits its alternate screen.
See [terminal setup](Documentation/terminals.md) and [the ARM shell
guide](Documentation/sessions.md) for PTYs, signals and pipelines.

Each attached shell keeps its own input and output. Files and device settings
are shared; administrative operations can affect the entire device. On PAN,
the remote path is OpenSSH to the guest's wolfSSH server, not the legacy
`remoted` protocol. The older direct bridge remains available to non-PAN
development builds.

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

The authenticated host gateway fetches an allowed HTTPS endpoint and returns up
to 96 printable ASCII bytes to the request's owning process. `get ip` queries
api.ipify.org; `gsm status` queries NetworkManager on the host. There is no internal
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
Standalone installable app sources live in the sibling
`pios-repository/apps/` checkout. Build there with `make native-apps` or
`make app-files`; set `PIOS_SDK` if PiOS is not its sibling. PiOS integration
tests accept a separate app source path through `PIOS_APPS`. Native app
builds do not publish packages automatically.

Run `make app-catalog` on the host. Then try these commands in PiOS.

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

For authenticated host-to-VITA throughput without filesystem writes, run
`python3 tools/bt_bench.py --info` and then
`python3 tools/bt_bench.py --window 16 --payload 448 --bytes 262144`
on the host. The bridge serves the benchmark exclusively for the duration
of that sample. See [Bluetooth diagnostics](Documentation/vita-iv.md#bredr-flow-control-and-throughput).

For end-to-end package installation timing, publish the standalone apps with
`PIOS_APP_CATALOG="$PWD/build/catalog" make -C ../pios-repository/apps/speedtest publish-dev` on the host, then use `pkg install speedtest`
and `speedtest` on PiOS. See [measurement modes](Documentation/apps.md#standalone-bridge-benchmark).

## Build and test

Install GNU Make, Clang, LLD, llvm-nm, llvm-objcopy, llvm-size, cc, Python 3,
uv, curl, iputils, and dosfstools. uv obtains Unicorn, PyNaCl, and pygame-ce.
The window uses Noto fonts. The firmware tests use fphelper with the
spreadtrum_flash LZMA implementation. Package names vary by distribution.

Some checks need firmware dumped from your own device, which is not included.
By default they are read from `~/Documentos/vita`; for the CM4 checks, pass
`ROM=/path/to/cm4.rom.bin`.

| Command | Result |
| --- | --- |
| `make` | PAN-enabled `build/pios.bin` and `build/arm/pios.elf` |
| `make legacy-arm` | Legacy ARM image for local compatibility tests in `build-legacy/` |
| `make sim` | Build and run the native shell (`build/pios`), without peripherals |
| `make preview` | Window screenshot at `build/emulator.png` |
| `make check-preview` | Validate private ARM shells in the emulator tabs |
| `make check` | Build, SHA-256 of local dumps, ARM integration and process/MMU tests, and native checks |
| `make check-proc` | ARM vectors, SVC/USR, MMU, timer IRQ, signals, descriptors, pipes, and ELF in Unicorn |
| `make check-storage` | Emulated SDIO, NV, FatFs, persistence, faults, and fsck on disposable images |
| `make logs` | Recent logs from the Linux applications |
| `make check-firmware` | Decompression and Bluetooth handshake emulation without accessing the phone |
| `make check-internet` | Live GET to example.com and loopback ICMP through Linux |

## Boot the physical device in RAM

Use the [PAN guide](Documentation/pan.md) to prepare the microSD and load the
image. If the USB watcher is set up, it takes `make queue-usb` for the next
attachment. A manual `make boot` requires exclusive USB access. The
VITA's SSH server is reached over its PAN address after DHCP; SSH does not
terminate on the computer that loaded it. The load is volatile and leaves stock flash
untouched.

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

The microSD supplies the persistent part of `/`. The kernel overlays virtual
devices, process information, executable lookup and temporary files. An
administrator can use ordinary card paths such as `/photos`. The compatibility
path `/sd/photos` reaches the same data. `/sd` remains available to older apps
and the restricted SFTP profile, but is omitted from `ls /`. Virtual mounts
take precedence over physical names, including FAT case variants.

With no usable card the embedded shell and resident commands remain available
on tty1. The normal desktop, installed applications and account files need
the card. No boot or recovery step formats it.

| Path | Backing storage and persistence |
| --- | --- |
| `/` | FAT12/16/32 card plus virtual mounts. The emulator uses an image. |
| `/tmp` | Fresh session directory on a checked microSD or a sparse 128 KiB FAT12 in RAM |
| `/var/tmp` | Persistent temporary files on the card |
| `/run` | Sparse 64 KiB runtime volume in RAM |
| `/internal` | Original FAT12 with in-RAM sector changes, discarded on reboot |
| `/stock` | Unmodified, read-only original FAT12. Missing sectors return `EIO`. |
| `/bin`, `/usr/bin` | Shared executable lookup for resident programs and verified packages |
| `/lib` | Alias for `/usr/lib` |
| `/proc`, `/dev` | Kernel information and device interfaces |

Example for a test image that does not already contain a `trial` directory:

```sh
mount /sd
mkdir /trial
cd /trial
touch note.txt
write note.txt VITA test
cp note.txt copy.txt
mv copy.txt new.txt
cat new.txt
rm new.txt
rm note.txt
cd /
rmdir /trial
umount /tmp
umount /sd
```

At boot PiOS tries to place `/tmp` in a fresh `Txxxxxxx` session inside
the card's `tmp` directory. The raw path `/sd/tmp` is protected while in use.
See [temporary sessions](Documentation/temporary-sessions.md) for ownership,
legacy migration and cleanup checks.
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

With a configured package repository, run `pkg -S sky` followed by `sky`
locally or `DISPLAY=:0 sky` from SSH. Use the phone's Up and Down keys to move
the sun and OK to exit. See the [display API](Documentation/display.md)
for framebuffer writes, keyboard events and animation ticks.

## License

MIT, see [LICENSE](LICENSE). Third-party code in `vendor/` keeps its own licenses.
