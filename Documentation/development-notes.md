# Development notes

Current host workflow: connect to physical PiOS with OpenSSH over PAN.
Use `make emulator` and `make emu-console` for emulator SSH; the listener
is loopback-only. The Arch C client, its install target, and its direct
login frontend have been retired. References to them below are historical.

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

## Connect from an Arch terminal

Run `make install-vita` on Arch to install the native Linux client in
`~/.local/bin`. With the Bluetooth bridge running, enter `vita` in your
terminal. Use `make console` to run from this tree or `vita --emu` for the
emulator. The ARM shell provides history, arrow keys, command and path
completion, and foreground job control. Use Ctrl+D on an empty line to
exit. The bridge still runs on Linux. Older bridges and images use a
limited command mode and print a warning.

See [terminal setup](terminals.md) for the optional
`ssh vita` configuration through Arch and [the ARM shell
guide](sessions.md) for PTYs, signals and pipelines.

`top` refreshes once per second. `ping` and `ping HOST` repeat at intervals of at
least one second, waiting for the previous response. On the VITA, hold the
green key for 600 ms, release it, and press 2 (C) to interrupt. A short press of
the red key also interrupts. A request already sent may finish on the bridge.
For scripts, use `vita --once top` or `vita --once ping`; each returns the command output.

## Two independent sessions

Run `tty` in the left pane to see `tty1`. The right pane uses `remote`. You can
also access that session from Linux with `make emu-console`. Use `exit` to
disconnect the client without stopping the VITA. For a one-off query, run
`vita --emu --once ps`.

The `remoted` service receives commands in the background. Each pane keeps its
own input and output. Files and device settings are shared. Administrative
commands such as `light`, `stop lcd`, and `shutdown` affect the entire device.
The remote session has the same privileges as the local one. The emulator
allows one instance per Linux user and passes messages through the encrypted
protocol in memory.

Each terminal starts a user-mode `sh` process on its first command. `procs`
shows the PID, PPID, state, terminal, ticks, and process name. `ps` in a PTY or pipeline lists user processes. The older
message view lists cooperative kernel tasks. See `cat /proc/tasks`. Commands normally run a real user process from PATH
(default `/bin`); use `./APP` or an explicit path for local programs. `run PATH
[ARG...]` retains its exit-status report and its legacy CWD-first lookup for
bare names. The child inherits descriptors and the working directory.
See [the application guide](apps.md) for the argument ABI.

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
See [job control and redirection](sessions.md) for `&`,
Ctrl+Z, `jobs`, `fg`, `bg`, `kill`, `wait`, `disown` and `nohup`.

The syscall supports three tickets per process. Normal network requests are
FIFO and expire after 30 seconds. Late or duplicate replies cannot complete a
different request; process exit clears its tickets. Update the ARM image and
host tools together so the authenticated foreground controls match.

### Applications

`ls /bin` lists the bundled shell, real system applets, and installed packages.
To try the volatile catalog, run `make app-catalog` on Arch, then
`pkg install hello` and `hello` in PiOS.
[Application inventory and package guide](apps.md).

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
| `make check` | Build, SHA-256 of local dumps, ARM integration and process/MMU tests, and native checks |
| `make check-proc` | ARM vectors, SVC/USR, MMU, timer IRQ, signals, descriptors, pipes, and ELF in Unicorn |
| `make check-storage` | Emulated SDIO, NV, FatFs, persistence, faults, and fsck on disposable images |
| `make logs` | Recent logs from the Linux applications |
| `make check-firmware` | Decompression and Bluetooth handshake emulation without accessing the phone |
| `make check-internet` | Live GET to example.com and loopback ICMP through Linux |

## Boot the physical device in RAM

See the [board map and protocol](vita-iv.md). Boot uses local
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

See [the 12.1 filesystem/SDK and migration contract](filesystem.md)
before adding a path, modifying /tmp, packaging assets, or touching a card.
Account logins prefer their persistent HOME; /tmp remains the safe fallback.
The two consoles keep separate working directories. Use `ls /` to see mount points and `mount` to check their
current status. Accessing a path mounts its volume on demand.

| Path | Backing storage and persistence |
| --- | --- |
| `/sd` | FAT12/16/32 card on the device; persistent 64 MiB FAT32 image at `~/.local/state/pios/microsd.img` in the emulator |
| `/tmp` | Fresh session directory on a checked microSD; sparse 128 KiB FAT12 in RAM if unavailable |
| `/internal` | Original FAT12 with in-RAM sector changes, discarded on reboot |
| `/stock` | Unmodified, read-only original FAT12; missing sectors return `EIO` |
| `/bin`, `/usr/bin` | Same shell, system applet and registered/signed package namespace; see persistent layout v2 |
| `/run`, `/var/tmp` | Independent sparse volatile RAM for runtime locks; persistent card scratch, respectively |
| `/swap` | Same existing file as /sd/swap; no duplicate allocation |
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

### Continuous updates and the Arch terminal

- On tty1, the ARM code in `drivers/console.c` requests samples from the USR
  shell. Keyboard handling lets the scheduler run between samples. To send
  Ctrl+C, hold green for 600 ms, release it, and tap 2. A short press of red
  also cancels.
- In an interactive PTY, ARM applets repeat top and ping. The emulator
  preview and legacy message clients keep their own sampling loop.
  External ICMP still runs on the gateway.
- At this stage, `make check` passed 28 tests plus 11 process tests. The Unicorn
  checks exercised repetition, return to the prompt, simulated hardware key
  input, and Ctrl+C.
- A new 88,072-byte physical load was confirmed. The interactive client was
  tested in a pseudoterminal against a real VITA, including Ctrl+C in both
  `top` and `ping` in one session. The green-key-and-2 shortcut on tty1 was
  tested in Unicorn. See [the board notes](vita-iv.md) for
  measurements.

### Volume and Bluetooth diagnostics

- `SYS_DISKS` on ARM and `disk_report` in `fs/block.c` implement `df`, `df -h`,
  and `lsblk`. The FAT at `/internal` is the volatile view of `/stock`. Neither
  covers the entire NOR flash. The first SD count was synchronous; check its
  latency separately.
- `make check-storage` passed nine image tests, including read-only access and
  checking space usage after writes and deletions in an image.
- A bridge timeout was observed on the VITA. The initial cause is unknown.
  The Unix client fix and ACL shutdown were tested with injected faults.
  Reconnection on the phone with the new image still needs confirmation
  for this revision.

### Physical microSD test and link recovery

- The 89,600-byte image booted. The FAT32 card mounted, `lsblk` reported
  7.4 GiB, and `df` counted 120 used sectors out of 15,489,024 usable sectors.
  The test did not write to the physical card. The synchronous count caused a
  bridge interruption, and the VITA authenticated again without rebooting.
  Unmounting succeeded.
- The 89,992-byte revision breaks the FAT32 count into stages. On physical ARM
  hardware, `disk_scan_tick` advances one sector per scheduler pass. Unicorn
  tests covered progress, a concurrent query, unmounting mid-scan, and space
  accounting after an image write.

### Physical catalog and storage verification — 2026-12-17

- After USB RAM boot, the VITA returned all four 12-character app names
  plus `pkg` over authenticated Bluetooth. The 95-byte reply used seven
  hexadecimal digits per digest. The restored Arch catalog returned
  `bench`, `hello`, and `pkg` with eight digits each.
- `mount` and `lsblk` showed a 7.4 GiB FAT32 card with the new session at
  `/sd/PIOS-TMP/T0000001`. Gateway ping took 505 ms including polling.
  This run checked listing and mounts. It did not install a package or
  exercise external ICMP.

### Physical terminal window verification — 2026-12-17

The 125,688-byte RAM image negotiated four outstanding terminal requests
with the Arch bridge. The ARM FIFO adds 456 bytes of BSS. In three bursts
of `tty` on 111 already-open private `vita` clients, all 333 replies matched
their original terminal names. Time to last reply was 3.687, 3.307 and
3.676 seconds, compared with 11.130, 10.753 and 10.950 seconds on the
previous single-request bridge. After closing the test clients, free heap
returned to 514,116 bytes and pages to 662/694. L2CAP stayed connected.
This measures concurrent requests over one link, not sustained workloads.

### VITA measurements on 2026-12-18

- The external app in `apps/speedtest` and its 32 KiB `linkdata` calibration
  package were published separately from the firmware. See
  [the measurement commands](apps.md#standalone-bridge-benchmark).
- On the physical VITA the same package (`linkdata@571fb513`) took
  64,003 ms before and 8,417 ms after the bridge update, including install.
  Both manual pattern checks passed. With the same five-entry manifest,
  12 catalog replies (948 bytes) took 2,170 ms before and 962 ms after.
  The new echo test checked 960 bytes per direction in 1,311 ms.
- The new 125,888-byte RAM boot negotiated `pipeline-v1` and window 4.
  The post-update boot logged `FAT copies differ at first sector` during
  the microSD guard check. Packages used RAM. The earlier storage backend
  was not recorded during the measurement. These single runs measure the
  complete app path and cannot isolate radio efficiency. No FAT repair
  was attempted. Check the card offline before further writes.
- On the new image `top` measured 3.21 MiB managed by the heap and page
  pool (526,752 bytes plus 694 pages). A sample with 180 KiB used showed
  3.04 MiB available. Rounded MiB fields can differ by 0.01 MiB when added.

### Physical EDR and transport sweep, 2026-12-18

- The 126,832-byte RAM image negotiated a 480-byte receive MTU. Both
  feature queries returned mask 31, including EDR ACL 2/3 Mb/s and
  three/five-slot support. HCI reported five 1,021-byte ACL buffers.
  The actual packet type on air was not traced. TX_SIZE stayed latched.
  HCI completions permitted 322 early ACL handoffs with zero credit
  timeouts by the end of the package tests.
- [Authenticated stream results](experiments/bt-2026-12-18.csv) record
  Arch-to-VITA payload only. The 64 KiB peak was 129,753 B/s. With three
  256 KiB trials per window and 448-byte payloads, median B/s were 64,217
  (16), 62,591 (20), 63,976 (24), and 62,972 (32). Window 16 with a
  cumulative ACK every eight packets was applied and made the default.
- The separate 32 KiB speedtest with RAM installation took 1,439, 1,534
  and 1,445 ms. The pattern check passed. The earlier 8,417 ms result
  was a single sample. The microSD guard issue remains unresolved.
  The transport test does not write to storage. The 32 KiB calibration is
  separate from the 128 KiB package limit. See
  [running it](vita-iv.md#bredr-flow-control-and-throughput).

### Recurrent microSD mirror mismatch, 2026-12-18

- The existing `/sd/swapfile` had a valid 512-byte PiOS header. Space
  grows as pages are written. Use `swapon /sd/swapfile 8M` and verify
  with `swapon --show`. A reboot loses the activation.
- With the VITA in USB disk mode, the first FAT sector was different
  in the two copies. Clusters 3–11 belonged to Filearray, System and
  System/moreringset/ENVSET.INI on the primary, and were free on the
  mirror. The swap header itself was at cluster 17586. No writer was
  observed causing the discrepancy. Compare the mirrors after clean
  PiOS shutdown and after a separate stock firmware boot to isolate it.
- ARM emulation reproduced EIO using a sparse image containing both FATs
  and all allocated clusters. The validated repair changed two sectors
  relative to the partition, 17641 (mirror) and 1 (free cluster count).
  Metadata was backed up first. Readback passed fsck and a separate
  copy passed ten ARM swap store/load/drop cycles. No guard was bypassed.
- FatFs sync_window now propagates a failed mirror write and retains its
  dirty flag. This detects failed writes and cannot prevent an interrupted
  update between copies. The injected mirror fault and make check-storage
  passed on disposable images.
- Physical boot after repair mounted `/tmp` at `/sd/PIOS-TMP/T0000002`.
  The original swap file activated on hardware. Both `swapon --show`
  and `top` reported 0 KiB used out of 8 MiB. No live memory pressure
  was induced on the phone. This confirms activation only.

### Boot policy, user commands and packages

- ARM boot reads a bounded, validated [fstab](fstab.md) from
  the card. The VFS maps `/etc` to `/sd/etc`. `SYS_FSTAB` handles explicit
  reloads via `mount -a` and `swapon -a`. Swap configuration persists.
  Processes and swapped pages start fresh on every boot.
- The ARM [file](file.md) applet inspects up to 512 bytes.
  All bundled commands accept `--help` and `--version`. Use `-V` for
  version and `-h` for help except on `ls` and `df`. Keep help lines
  within 26 columns. A timer interrupt during shell input can now resume
  the ready shell for one additional slice before replying.
- [pkg](pkg.md) uses `-Sl` for the catalog, `-S` to install
  or replace, `-Q` for installed versions and `-R` to remove. `SYS_PKG`
  queries and removes locally. Keep the 128 KiB package limit distinct
  from the legacy 32 KiB transport and the speedtest calibration file.
- These paths run in the ARM build. Tests use Unicorn and disposable FAT
  images. The native host simulator remains a limited command subset.
  This revision still needs physical boot and microSD verification.

### ARM display devices

- [Display API](display.md) covers exclusive `/dev/fb0`
  full-frame writes and blocking `/dev/input0` reads. The USR process
  owns a 160×128 RGB565 buffer. The kernel shares the console LCD path.
- `sky` is a standalone catalog app. Unicorn runs the ARM ELF and checks
  pixels, key input, concurrent terminals, exit and interruption in
  `tests/display.py`. Hardware timing remains unverified.
- DISPLAY defaults to :0 on tty1 and unset remotely. Use `DISPLAY=:0 sky`
  to opt in for one command. Read [sessions](sessions.md)
  for the environment ABI, foreground groups and terminal backpressure.
  All authenticated sessions may open either device independently.
  Graphical clients call display_open in usr/graphics.h.
- tests/sessions_abi.py exercises an ARM package across execve, large and
  binary terminal writes, independent device lifetimes and group SIGINT.
  These tests run on Unicorn. The native command simulator has no USR ABI.

### Bluetooth incident diagnostics

- Physical ARM builds measure scheduler callback durations. The kernel logs
  callbacks taking at least 50 ms (rate limited), user faults, exit statuses
  of 128 or above, and framebuffer and input device opens and closes.
- `dmesg -b [PAGE]` reads the latest disconnect history in RAM. The Arch
  bridge collects it on reconnect. See Documentation/vita-iv.md for fields.
  Scripted controller tests cover disconnect and reconnect across timer wrap.
  The new instrumentation still needs a physical boot and disconnect test.

### Signed HTTP repository v1

- See Documentation/repository-v1.md for the wire format, trust model,
  publisher test vector and gateway requirements. The PiOS kernel verifies
  the signed index in RAM. The configured gateway relays HTTP bytes.
- tests/repository.py runs a temporary HTTP server with an ARM Unicorn
  client. No live publisher or physical handset is needed. The default
  build still selects the local development catalog until provisioned.

### USB package provisioning

- `make usb-image` prepares a separate image for the device. `make queue-usb`
  uses this image and reads local public settings from
  `~/.config/pios/repository.json`. Keep private signing material outside
  PiOS. The default development image still uses the session catalog.
- Signed installs and the catalog persist with SD-backed temporary storage.
  An ARM FAT32 test installed all seven local packages and verified offline
  listing, hello execution and swap activation after reboot. On the VITA, the user confirmed app
  and SD swap persistence across boot. Remote queries showed breakout 1.4.0,
  a signed catalog and /sd/swap at 8192 KiB. RAM swap was not configured.
  See Documentation/vita-iv.md.

### Shell job control and app output

- Implemented in ARM kernel and USR code. Descriptor duplication, /dev/null,
  process groups, stop and continue, waiting, disown, hangup and exec
  dispositions run inside PiOS. The native simulator lacks these features.
  The C client transports terminal bytes and window changes.
- Unicorn tests in tests/job_control.py, tests/display.py and
  tests/preemption.py cover descriptor ordering, terminal isolation,
  suspension, foreground restoration, hangup and continuous bench output.
  A host pseudoterminal exercises the client. No on-device verification
  of this revision. See Documentation/sessions.md for protocol limits.
- Standalone package builds are bench 1.1.0 and breakout 1.5.0.
  Rebuilding the kernel alone does not upgrade SD-installed packages.

### Native vita and PTY sessions

- tools/vita.c replaces the interactive Python client. Build and install
  with make install-vita. The authenticated Linux broker still uses Python.
  Read Documentation/terminals.md for ssh vita through an Arch account.
- drivers/tty/pty.c and kernel/proc.c implement the byte queues, terminal
  settings, process signals and timer waits. usr/line_edit.h and the ARM
  shell handle editing and concurrent pipelines. See Documentation/sessions.md
  for implemented flags, filter bounds and the private master protocol.
- tests/pty_stream.py connects a native client on a Linux pseudoterminal to
  the emulated ARM device through an isolated broker. The physical VITA
  responded to native tty and pwd in pre-PTY command mode. Physical PTY
  operation remains unverified.
- An isolated OpenSSH test ran ssh with the example Host stanza against
  sshd -i on local pipes. An ephemeral account key and host key, a forced
  native client and a temporary broker socket were used. The emulated
  VITA ran echo connected | wc -c and returned 10. No listening TCP port
  or persistent SSH configuration was created.
- A second isolated OpenSSH session used the installed native client and
  the running Bluetooth bridge. The physical phone returned pts3 for tty
  and the client exited cleanly. This was legacy command mode. Both SSH
  tests ran without privileges to update system login records.

### Direct Bluetooth development login

- Use microSD as the default persistent storage. Direct sessions use /root
  backed by /sd/root and /etc/vita.key backed by /sd/etc/vita.key.
  The root session has administrative access. See the current credential
  policy below. Local and legacy sessions retain their cwd.
- Install BlueZ headers and libsodium for the native Linux client. See
  [direct login](terminals.md#direct-bluetooth-login) for
  vita --init-card, make boot-direct, bt status and vita --bt ADDRESS.
  USB still loads RAM and supplies fresh boot randomness. The loader
  exits without starting a gateway in direct mode. Keep the normal
  USB watcher and the manual loader mutually exclusive.
- Real ARM code implements the inbound connection state machine, card
  credential lookup, packet authentication and PTY. tests/channel.c uses
  scripted HCI mailboxes. make check-direct uses a local packet socket
  between the C client and ARM Unicorn, plus a disposable FAT image.
  Verified wrong password rejection, successful login, clock sync, PTY,
  gateway status and reading a file from /root after a second ARM boot.
  Direct Bluetooth radio operation remains unverified on the device.
- One direct link at a time. The direct mode has no internet gateway.
  Android Bluetooth tethering, IP networking and an on-device SSH server
  are outstanding. Existing SSH through Linux still terminates on Linux.

### PAN and SSH development image

- See [the PAN guide](pan.md). Make pan builds an independent
  ARM image. Make boot-pan uses USB for RAM loading and entropy only.
  The optional image runs its own IPv4 stack and SSH server. Keep the
  standard bridge and direct L2CAP builds available for regression tests.
- Use the microSD for /root, the NAP address and bond, SSH host identity
  and password verifier. The PIN or password should never be logged.
- make check-pan uses a real Linux OpenSSH client, ARM wolfSSH, the PiOS
  PTY and ARM lwIP with a virtual Ethernet NIC. The physical BNEP path
  and Android route remain unverified. Do not infer radio throughput or
  dynamic memory use from the emulator or ELF file size.
- PIOS_LIVE_TEST=1 make check-pan passed on December 19, 2026. OpenSSH
  retried after an incorrect password, reached /root, interrupted a gateway
  ping and fetched both chunked local HTTP and live example.com HTML. The
  test used libslirp for IP routing. The device image was 308,816 bytes
  with 207,052 bytes of BSS. OpenSSH reported classical key exchange.

- The PAN loader supports one-time microSD setup via USB, keyed to the queued
  image digest. The previous physical boot returned BT=0 without nap.mac.
  The new ARM setup ran twice on a disposable card without replacing files.
  Never log the setup payload, host key or password.

### PAN pairing diagnostics
- Run `uv run --no-project --with unicorn python -B tests/pan_pairing.py BUILD_DIR`
  on the linked PAN image. Synthetic controller events exercise peer filtering,
  PIN display, confirmation, error retention, backoff and NAP timeout recovery.
  This does not test the radio. The local console prints a fresh PIN only for
  a legacy request. SSP prompts the user to accept on the configured phone.
- On authentication failure or missing key after restoring a bond, retry without
  the cached key in RAM. Preserve the card copy until a new bond succeeds.

### PAN terminal management and SSH recovery

- The optional PAN build supports Classic discovery and one saved NAP.
  On tty1 run `bt scan`, wait, then `bt list`, `bt pair N` and, after
  confirmation, `bt connect`. Disconnect before switching or forgetting.
  A card with SSH credentials no longer needs a preselected nap.mac.
- Capture `bt status`, `service sshd status`, `bt stats` and `dmesg` before attempting
  `service sshd restart` locally. Restart closes SSH sessions and retains PAN.
  See Documentation/pan.md for counter meanings and test coverage.
- ARM code uses demand-allocated SSH receive buffers, TCP keepalive,
  a 65,535-byte receive window and MSS 1460. BNEP output reserves five
  frames for SSH and ARP alongside sixteen ordinary frames. The host queue
  test stubs BNEP. Unicorn exercises injected discovery events and OpenSSH
  through virtual Ethernet. Physical reconnection under load and throughput
  remain unverified. The cause of the reported outage is unknown.

### PAN scan recovery

Classic inquiry requests 7.68 seconds of discovery. The local manager
ends the scan after 11 seconds and requests cancellation even when GAP
never emits completion. Use `bt scan stop` on tty1. Capture `bt status`
and `dmesg` when discovery fails. ARM event injection covered rejected
Inquiry, missing status, missing completion, timer wrap and late completion.
The tests stub cancellation. Real radio discovery remains unverified.

### Classic discovery while tethered

The VITA reported Inquiry rejection 0x0c while apparently connected.
The PAN build now rejects scans on an active link before submitting HCI
Inquiry. Disconnect explicitly from tty1 to avoid an unexpected SSH loss.
During teardown, discovery waits for ACL release. An offline 0x0c schedules
one basic inquiry attempt within the original deadline. Mode selection and
controller responses were tested with injected ARM events only.

### Cooperative service lifecycle on PAN builds

- Register built-in services during boot in init/main.c. SYS_SERVICE accepts
  requests from tty1 and status queries from any terminal. kernel/service.c
  processes transitions outside the syscall and protocol callbacks.
  kernel/sched.c polls registered services. Avoid issuing network lifecycle
  commands by pausing scheduler tasks.
- net/ssh/server.c owns wolfSSH, the TCP listener and client cleanup.
  net/pan/pan.c handles the Bluetooth HCI, discovery, BNEP and DHCP.
  The two services share the lwIP network stack. SSH has no private
  process or simulated PID. Commands are documented in Documentation/pan.md.
- The Arch test device ran NetworkManager NAP with dnsmasq and BlueZ.
  DHCP, ping, SSH and a 1 MiB LAN download were observed on the previous
  image. The new power controls require a physical test. ARM service tests
  substitute hardware callbacks and exercise the real shell and syscall.
  OpenSSH tests use a virtual NIC. The emulator's larger instruction budget
  follows the authentication work from loop_io to schedule.

### SSH client authentication

- net/ssh/config.c reads the documented sshd_config subset and matches
  complete OpenSSH key records for root. wolfSSH verifies signatures using
  wolfCrypt. Public keys are managed over SSH on the microSD. Keep client
  private keys out of the repository, firmware and USB setup data.
- tests/pan_keys.py covers ARM configuration parsing, alternate ports,
  invalid policy rejection and key-only OpenSSH login on a disposable FAT.
  tests/pan_ssh.py offers an unrelated key, tests password authentication
  and reconnects using only an authorized Ed25519 identity.
- The physical VITA received its public key and config through SSH. Verify
  login on the next boot before disabling the password fallback.

### SSH exec on PAN builds

- Authenticated wolfSSH exec requests start user-mode PiOS sh -c in /root.
  Plain exec uses three pipe descriptors and reports stderr as SSH extended
  data. An explicit PTY request uses the terminal driver. The root shell's
  exit code survives reaping until the session is closed.
- Each non-PTY exec takes three of the eight kernel pipes. A pipeline also
  needs pipes between stages. Commands are single lines up to 505 bytes.
- OpenSSH against emulated ARM verified Ed25519 login, exit 37, 5120 binary
  bytes through cat | cat, missing-command stderr and status 127, and echo
  with and without a PTY. Physical SSH exec still needs a new RAM boot.
  Keep account keys on the microSD and out of the boot image.

### Multi-tap input and standalone editor

Hold the green key for 600 ms, release and press 1 in the shell to cycle
abc, ABC and 123. The mode is visible in the header. Short # still submits.
The package in apps/nano uses # to change case and OK for newline. See
apps/nano/README.md for save recovery, input limits and SSH shortcuts.
Unicorn ARM tests covered shell case switching, the editor's LCD/keypad
and PTY frontends, staged replacement, backup conflict and discard.
Physical validation remains pending.

### Editor, package events and visible emulation

- Keep an interactive emulator visible when running visual checks for this
  user. Separate destructive test fixtures and fault injection from the
  interactive window. Tell the user which checks are headless.
- SYS_ALLOC_PAGE maps a fresh writable user page, accounted and reclaimed
  through the normal process page table. nano 1.1.0 uses a bounded block
  cache and microSD spill. See apps/nano/README.md for storage limits.
- NET_OP_PKG_WATCH delivers owner-only URL and byte events. PAN reports the
  URL after overrides. The CLI waits for publication before reporting success.
  pkg 1.1.0 adds pkg -Sy NAME. See Documentation/pkg.md.
- Emulator media hooks translate user pointers through the guest's L1/L2
  tables, including split sectors. The hardware driver already uses SDMA
  bounce buffers. No test here confirms physical hardware.
- ARM tests compared a 71,400-byte input after edits at both ends, exercised
  a failed save, checked a bad signed refresh, and staged a 640 KiB download.
  OpenSSH in the visible emulator updated pkg, installed, queried, removed
  and reinstalled nano from signed HTTP catalog serial 12.

### PAN performance investigation on physical VITA IV

The first scheduler and mailbox revision downloaded a local 1 MiB file
over PAN at 59.5 KiB/s with four extra SSH sessions including top and
10.2 KiB/s with torus added. Without the four sessions, the corresponding
rates were 80.6 and 18.4 KiB/s. These are individual runs. The second
revision adds RX buffering during display transfers and user execution,
direct SSH PTY byte transfers and a smaller TCP window. FIFO host tests
and ARM emulation of PAN, SSH, PTYs and process handling passed. USB
queueing alone does not establish performance on hardware.

The second image subsequently booted on the VITA. All five 1 MiB HTTP
transfers completed. Rates were 81.2 KiB/s alone, 74.0 with CPU stress,
22.2 with torus, 71.3 with four extra SSH sessions including top, and
16.8 with both torus and those sessions. Graphics contention remains
open. See Documentation/pan.md for counters and measurement conditions.

### Physical scheduler and display controls

On image f6787130f1e2, a 1 MiB HTTP transfer reached 80.7 KiB/s idle,
74.6 with CPU stress and 20.2 with torus. Pausing the LCD task left
its elapsed counter unchanged but only yielded 19.2 KiB/s. A temporary
renderer skipping framebuffer writes reached 24.9 KiB/s. Two finite
user loops with no syscalls delayed ping replies by about 4.5 seconds.
See Documentation/pan.md. The physical bottleneck remains unresolved.

After the first boot, a second image d2473d5231ea was queued with a
shorter timer period and matching ACL completion handling. Host tests
cover RGB565 strip rotation, RX slot ordering and ACL completion matching.
Unicorn ran 13 process tests including a board-mode yield with a fixed
clock. These checks do not establish physical timer or link performance.

### PAN receive window restored on hardware

With Arch Wi-Fi at 5240 MHz and one interactive SSH terminal, the physical
VITA reached a median 173.1 KiB/s over three 1 MiB local HTTP transfers
with TCP_WND 65535, versus 95.4 KiB/s with 23360. The larger window
is the current default. See Documentation/pan.md for the queue counters
and radio limitations. Image ceee9229b4f0 booted in RAM.

### Physical LCDC validation, 2026-12-19

- RAM image 8f88ef23 completed LCDC scanout on the VITA. The operator
  confirmed terminal colors and orientation. The screenshot command
  captured a 160x128 torus frame with a 56 FPS overlay. This is a software
  frame count. The Unicorn LCDC test injects the hardware completion bit.
- Over Bluetooth PAN to the Arch HTTP server, three 1 MiB transfers with
  the terminal visible measured 130.5, 174.6 and 174.5 KiB/s. The prior
  median was 173.1 KiB/s. This measures the local link only.
- During SFTP retrieval of the screenshot, HCI reported 0x08 and BlueZ
  reported a timeout. DHCP recovered automatically after about 18 s.
  The SSH hangup killed torus, so subsequent transfers without its PID
  must be excluded from loaded measurements.
- The PNG was retrieved via SSH exec after reconnection. Its chunks
  passed CRC checks. Later ping and SSH stopped responding
  while the ACL was connected. Arch manually disconnected it. Check
  `bridge link` and sysfs for BNEP: Arch renames bnep0 to enp3s0f4u4,
  so the absence of bnep0 alone says nothing about link health.
  The operator reported a frozen screen. The cause remains unknown.
- Keep the original comparison points separate: 173.1 KiB/s idle,
  130.8 with torus key 3, 61.9 at full speed. Measure uncapped first.
  Keep PIO recovery. Current LCDC completion is scheduler-polled and
  the HUD is composed in software. Future work includes reducing
  copying between the two surfaces, LCDC OSD composition and a display
  completion IRQ. Verify bus contention, SRAM availability and FMARK
  wiring before relying on them. LCDC does not render 3D geometry.

### CM4 and PAN validation pointers

- Use [the PAN guide](pan.md) for pairing, commands,
  mailbox counters and the conditions for ARM9 DHCP takeover.
- Put dated rates, firmware IDs and hypotheses in
  [PAN validation notes](pan-validation.md), not here.
  Treat physical measurements separately from Unicorn coverage.
- [CM4 integration tests](experiments/cm4-atlas/net-live/README.md) distinguish
  the delayed mailbox reply during SD I/O from Bluetooth HCI 0x08.
  The DHCP fix is not a radio fix. Do not infer that LCD scanout,
  watchdogs or register masks explain every drop.
- Keep credentials out of logs. Check the active peer, image and
  clock domain before comparing HCI or PAN measurements.

### Heap pressure, process diagnostics and restricted execution

- ARM SDK heap exhaustion returns NULL. Invalid and duplicate frees still
  trigger the SDK integrity checks. Read /proc/meminfo for free heap, largest
  free allocation, allocation failures and last rejected request in bytes.
  The counters cover failed free-list searches only. Swapping user pages
  does not enlarge the separate kernel heap.
- Use ls /proc and cat /proc/1/status (substitute a live PID). Each status
  open snapshots mapped, resident and swapped user pages in KiB. Kernel stacks,
  page tables and heap allocations are outside these process counts.
- The PiOS shell command restrict /bin/hello starts an ELF with an empty
  environment and only descriptors 0 through 2. The kernel filters system
  calls before dispatch. Reads require stdin, writes require stdout or stderr.
  No path opens, scripts, exec, fork, network, ioctl or administrative services.
  Standard streams can still carry sensitive data or terminal control sequences.
  Review redirects before use. This opt-in mode has no CPU or memory quotas.
  Regular launches inherit the calling process UID and primary GID.
- Run make check-core check-mm without device dumps. The ARM tests use
  Unicorn and disposable images. make check-security selects isolation tests.
  make check-all also requires the local integration dependencies and dumps.
  These tests do not measure radio speed or verify physical RAM under load.

### Credentials and memory ownership

- Read [credentials and memory](credentials-memory.md) for
  setpriv, FAT ownership policy, /proc/memstat and OOM selection. Keep
  ordinary root sessions distinct from opt-in privilege drops.
- Run make check-core check-mm. These ARM Unicorn tests verify UID/GID
  inheritance, access denial and sharing, accounting totals, SIGKILL,
  retry after a full swap fault and reclamation.
- Physical VITA IV, 2026-12-26, USB image a0da6a03. OpenSSH verified
  UID/GID changes, denied root regain, private and shared FAT32 access,
  raw SD path denial, memstat and PID status. A temporary UID 31701
  workload with swap disabled triggered one OOM selection (PID 92,
  requester 91, 354 pages). The parent verified status 137 and successful
  allocation retry. The 8 MiB SD swap was reactivated and the test files
  removed. Full swap fault recovery was only tested in Unicorn.

### Swap pressure and refaults, 2026-12-26

- On the physical VITA before the second-chance change, the operator
  reported UI stalls during anonymous allocation with desktop active.
  ICMP still worked. With desktop and rin-service stopped temporarily,
  the highest sample was 8188/8192 KiB. The OOM log recorded PID 212
  killed for PID 202. Both services resumed without a reboot.
- ARM reclaim now gives reloaded pages a second chance across both
  executable and swap backing. The flag fits existing user_page padding.
  Run tests/anon_reclaim.py with PIOS_ARM_BUILD=build for the PAN ELF.
  Unicorn reproduces the repeated data fault with the old kernel.
- Physical RAM boot with e4534ca2 queued, desktop, monitor and rin-service
  running. The same 208-page workers reached four acknowledgments in
  17 s versus 31 s before the change (different initial swap occupancy).
  Last sample 6520/8192 KiB before the host ended the 55 s SSH test.
  All 55 pings returned. OOM count stayed zero. Slow callbacks still
  reached 1297 ms for proc and 466 ms for tty1. Neither counter measures
  key-to-display latency.
  The operator reported occasional stalls but good usability during load.

### Integrated peripheral controls

- The master ABI keeps UID/GID at 84–89. Use SYS_AUDIO_CONTROL (90),
  SYS_VIBRATE (91) and SYS_SIM (92). Rebuild clients from the isolated
  peripheral tree before using these calls on master.
- Run make check-peripherals and make check-audio. The ARM tests model
  the vibrator bus and exercise FAT persistence. SIM protocol tests use
  scripted replies. Only slot 1 has a probe. The integrated image needs
  physical verification. For the microphone now on master, see the recovery
  notes below and Documentation/microphone.md.

### Multiblock SD and asynchronous swap on the VITA, 2026-12-26

- ARM image 44a7ddf5 booted in RAM. A 64 KiB random SFTP file matched
  byte for byte after upload and again after both memory pressure runs.
  The initial transfer added 16 multi-block writes. See /proc/sdio and
  Documentation/vita-iv.md for request accounting and fallback paths.
- With desktop, monitor and rin-service active, nine 208-page workers
  reached 6512 KiB of SD swap in 25.6 s. The previous image reached
  6520 KiB in about 51 s. The highest logged slow proc interval fell
  from 1297 to 256 ms. These are single runs with different interactive
  activity and rate-limited logs, not guaranteed latency bounds. The
  operator reported smoother interaction. All nine workers exited cleanly.
- A second run checked all 832 pages across four workers after reaching
  2220 KiB of swap. No mismatches. Across the runs, 391 asynchronous
  reads, 2196 writes, 84 forced waits, zero DMA errors, zero OOM kills.
  The host received all 54 and 37 ping replies respectively. Temporary
  files were removed. Swap remained active at 180/8192 KiB.
- make check-storage, check-proc and check-mm passed. Controller error
  injection, partial writes and late FAT mirror errors are simulated.
  No forced power loss or card removal on the physical VITA.

### Speaker volume calibration

The ARM local DMA path now preserves signed PCM at 100% after software
volume scaling. Analog gain and A2DP scaling are unchanged. Start listening
at 10% when upgrading from the former quarter-amplitude speaker path.
Breakout 1.9.1 separately doubles its cue amplitude on both routes.
make check-audio and the package check-pcm passed locally. Emulated DMA
samples establish digital amplitude only, not acoustic output or distortion.

### Microphone recovery on master

The recovery series through 38a74c9 ports local, opt-in capture to the
current audio ABI. make check-mic and make check-audio cover simulated
MMIO. On the physical VITA IV, the stock-derived profile with I2S lane 1
and PGA 7 showed a quiet/speech-window level change. A separate 5-second
PCM file was measured; intelligibility was not evaluated. See
Documentation/microphone.md for the two distinct tests and limitations.
System changes permission/gain without opening a capture stream.

### VITA stock recording and FAT mirror, 2026-12-26

The stock recording assert showed both codec halves enabled, PGA 7 and
input lane 0. See Documentation/microphone.md. The experimental ARM build
passed check-mic and check-audio locally. This stock snapshot preceded
the physical lane-1 comparison documented above.
On the same card the mirror marked clusters 25–35 free. Raw bytes there
matched all 42,888 bytes of the stock WAV. FSInfo overstated free clusters
by 11. Backed up metadata and allocated clusters on Arch, validated a sparse
copy with fsck.fat -n, repaired only partition sectors 17641 and 1, and
verified all 16 MiB of metadata by rereading. The responsible writer and
persistence through later stock boots remain unconfirmed.

### Signed A/B development boot

See Documentation/boot-ab.md. make check-boot-ab exercises the shared
ARM selector and SD verifier under Unicorn and the Arch slot backend.
PAN transport tests substitute SSH/SFTP. Slots and boot confirmation
currently reside on Arch. The normal USB watcher is unchanged unless
--ab is selected. No NOR writer or autonomous boot is present. Physical
PAN delivery and rollback are unverified.

### SD layout v2 and A/B development

See Documentation/pkg.md and Documentation/boot-ab.md. On the VITA SD
via Udisk, the migration retained all 782 existing files byte for byte.
The remounted partition image contained 24 named apps plus 103 registry
and catalog files. Both FAT copies matched and fsck passed. Keep the
legacy package store for recovery. Do not update both stores independently.
The ARM emulator recognized desktop, breakout and nano on a disposable
copy. Signed coreutils install, reboot and removal passed in Unicorn.
The live phone has not booted this layout as part of these checks.
Mapped-slot callbacks were tested on memory buffers. The physical NOR
backend and autonomous reset path are still outstanding.

### Physical validation of SD layout and signed USB trial

SSH on the VITA confirmed 24 earlier packages, /usr/bin, V2.READY and
8192 KiB of active swap. The archive of 27 package payloads was recovered
by matching the signed serial 119 index. Serial 120 adds coreutils 1.0.0.
The previous VITA image rejected this new signature. After the USB trial,
pkg -Sy coreutils installed it over PAN. Tested coreutils echo, uname,
mkdir, touch, cp, mv, ls, rm and rmdir over SSH. Reboot after installing
coreutils was tested on a copy in ARM emulation only.

The physical VITA verified a signed 806060-byte bundle received by SFTP.
The Arch A/B loader confirmed slot B release 3 via USB and BT=1. Slot A
remains the earlier kernel. The normal USB queue now holds the same new
kernel. No NOR program or autonomous reset was tested. See Documentation/boot-ab.md.

### Independent reset build — offline only

See [SC6531E reset](vita-reset.md). Run make check-vita-reset
for the separate build-vita target. Four Unicorn tests passed with the
SC6531E SFC/ADI model. The loader reaches the kernel entry, and the
confirmation function is tested separately. Seven generic A/B tests and
four USB watcher tests also passed. The NOR kernel embeds the private
controller firmware. Keep offline fixtures, dumps and keys private.
No hardware flash, watchdog timeout, or independent cold boot was tested.
The regular USB queue remains unchanged.

### VITA reset diagnostics

See Documentation/vita-reset.md. On hardware the 60-second watchdog
countdown ended with USB re-enumeration and a dark display. A separate
read-only RAM probe returned ef4016 twice, SR1 0x38 and all ones instead
of the SFDP signature. PiOS resumed via USB boot. Keep NOR programming
disabled for these results. Confirmed-bank fallback under those conditions
is tested in Unicorn only. No NOR deployment has been performed.

### NOR installation and SD update checkpoint

See Documentation/vita-reset.md for the pinned USB tool and signing flow.
The physical FDL2 backup passed two full reads. After reset SR1 remained
38h and SR2 02h. Do not assume the FDL leaves a writable NOR. The driver
refuses the observed protection. The legacy EF4016 geometry is a board
assumption under strict checks, not a confirmed silicon revision.
The initial full-device write, cold boot, recovery and physical rollback
are untested. No firmware was flashed. ARM emulation exercised the
kernel installer with an injected reader, not the physical SD callback.
The normal USB queue is separate and never applies /sd/update.ab.

### VITA volatile SR trial

The RAM diagnostic reported 0238 -> 0234 -> 0238 and rc=0 on the handset.
No array program or erase was attempted. This supersedes the earlier
blanket SR1=38h refusal only for the installed PiOS legacy profile.
The A/B driver now scopes the temporary status change to bank A callbacks.
Bank B keeps 0238. See Documentation/vita-reset.md for failure behavior.
Hardware evidence covers the status transition only. Flash installation
and physical rollback remain untested. Keep the SR trial out of the USB queue.

### Physical NOR scratch sector

The isolated RAM trial programmed and verified 32 bytes at 0x393000,
erased and verified the 4096-byte sector and compared matching before
and after BLAKE2b-256 hashes over 4 MiB. The initial digest differed from
the previous FDL2 backup. See Documentation/vita-reset.md. No firmware
deployment. Keep build-sector-trial out of the USB queue. It performs
a real write on every matching board boot. Physical A/B remains untested.

### Physical startup investigation, 2026-12-27

Two full readbacks matched the installed bootstrap revision 72935f4a.
A USB diagnostic kernel with its own USB initialization reached the
scheduler and the user confirmed the local terminal. A separate FDL1-assisted
RAM test ran the installed cold routine, compared the copied stage against
NOR and used its selector, probe and loader with writes denied. Selecting
A took about 13 s and probing and loading took another 27 s before the
jump. USB timing includes host logging. These timings precede the I-cache
and single-inspection changes. FDL1 initializes hardware before the test,
so this alone cannot establish battery-only startup. The ARM reset suite
passed 11 cases including the IRAM gate and cache state. Keep the original
backup distinct from both installed revisions and diagnostic RAM images.

### VITA handoff and verified NOR write, 2026-12-27

The prior loader stayed dark for 90 seconds on battery. Its diagnostic
handoff stopped between the I-cache marker and the next marker across
CP15 c7,c5,4. With that operation removed, the revised RAM bootstrap
started the signed kernel from slot A on the physical VITA. The owner
confirmed the local terminal without a microSD. See Documentation/boot-ab.md.
The 41,404-byte loader from f4872c2 was installed with a single full NOR
transfer. FDL2 returned A4 at END and the first read timed out. In a fresh
USB session two full physical reads matched the intended SHA-256
a3c3413c14b25ff4d92b6c5a99a73fb2013bd926c92e022604a11af0d441667d.
All differences were within the loader. Never infer success from A4 alone.

The owner then disconnected USB, power-cycled the handset and confirmed
startup on battery alone without the microSD. This establishes independent
boot of confirmed A. Physical trial rollback and startup with the card
were not exercised in this run.

### First physical PAN update and rollback

On 2026-12-27, SFTP over Bluetooth delivered a signed release 2 watchdog
fixture to the microSD. A byte-for-byte download check preceded the rename
to /sd/update.ab. Release 1 reported B pending at 13045 ms. The trial
deliberately never initialized the LCD or SD and never confirmed. The
owner observed the automatic return to PiOS. SSH over PAN reconnected
after the watchdog interval and dmesg showed a confirmed boot and SD
swap. A was the only bootable OS in this test. Its old log still labels
every physical boot USB. There was no raw NOR dump of the trial marker.

System 2.4.1 had no microphone controls. Published System 2.5.0 in signed
catalog 121 and installed it on the VITA with pkg -Sy system. The ARM
control tests passed in portrait, landscape and unsupported mode. These
tests do not establish physical capture on the updated system.

Signed preview release 4 (1,032,280 bytes) was uploaded by the same
verified SFTP path. A reported B pending at 32423 ms. Release 3 was
a local build only. Keep all signing material outside the repository.

The owner saw the release 4 logo, made no selection and observed a reset.
The previous release returned over SSH with its legacy USB label and a
confirmed handoff. This also exercised rejection of a full-size preview.

### Successful physical B confirmation, 2026-12-27

Normal release 5 (1,032,088 bytes signed, no approval prompt) matched
its SFTP readback. The previous kernel reported B pending at 34596 ms
on the installation boot. After a separate power-on the handset reported
`kernel boot NOR B`, desktop framebuffer open at 4021 ms and
`boot handoff confirmed` at 4314 ms. SSH, System 2.5.0 and 8192 KiB
of active SD swap were verified. These timestamps exclude the loader.
The owner estimated roughly 20 seconds from power-on to the release 4
preview logo. The loader installed at that point had no early LCD output.
The kernel showed the logo while provisioning, without a fixed splash delay.


### Early logo and minimal secure confirmed boot, 2026-12-27

The physically validated loader now paints the exact existing PiOS logo before
NOR inspection. Unknown/timeout panel fails open. The kernel keeps the frame
only for a recent matching handoff, otherwise retains the standard init.
A metadata snapshot orders candidates but cannot authorize execution: signed
manifest and exact RAM BLAKE2b must verify. On ordinary boot load only the
newest authenticated confirmed bank (1 signature, 1 hash); pending trials
require authenticated previous GOOD and the trial itself, retain marker and
watchdog policy, and preserve the fallback. Installer/confirmation unchanged.

Two read-only FDL1 RAM probes on B5 measured logo 259/260 ms, old loader
inspect+byte-copy+hash 23,490 ms versus new 5,904 ms, 0 persistent writes.
A6 was installed directly as a pending signed trial alongside new loader,
retaining B5 and every factory/NV byte. Two full NOR reads before and after
the one factory transfer verified image integrity despite END 0xA4. The
actual A6/B5 production-signed ARM model exercised trial and rollback.
A6 then booted on battery with SD and confirmed; authenticated dmesg showed
splash 260 ms, meta 9/signatures 291/copies 1,846/hashes 9,653 ms, 12,068 ms
stage-to-handoff (both signed payloads on first trial), desktop framebuffer
4,017 ms and confirmation 4,306 ms after kernel entry. See
[boot-ab.md](boot-ab.md) and [vita-reset.md](vita-reset.md).
Do not treat FDL1 or kernel timer intervals as power-button wall time.
No signing material, NOR dump, signed bundle, generated audio or logs belong
in commits.

### Optional USB recovery reader, 2026-12-27

Owner requested a blue USB-only progress screen for backup/read diagnostics.
`make vita-recovery-readonly` builds a separate FDL1 RAM monitor. The fixed
read-only protocol sends two full mapped 4 MiB NOR reads with 4 KiB CRC32
blocks, reads exact ACKs, and displays VERIFIED only after host SHA256 and
byte equality. Owner saw the physical blue screen; 2,048 block ACKs, two
matching 4,194,304-byte backups, final DONE. Comparison against the earlier
installed candidate showed exactly the 1,024 A6 trial/confirm marker bytes
changed to zero, confirming A6; both signed banks, loader, factory/NV intact.
No FDL2, SD/NOR writes, reset/jump. Keep dumps private outside Git. This
optional monitor is not part of normal boot and cannot represent progress
inside proprietary factory FDL2. See
[Documentation/vita-recovery-readonly.md](vita-recovery-readonly.md).

### Recovery and boot diagnostics

The read-only USB tool pins the validated RAM payload using a sealed
Linux memfd. The host test covers replacement, attempted mutation and
wrong digest. Terminal selection failures use a separate NOR-only error
screen with recovery instructions after successful panel setup. In the ARM
model, an empty pair displayed the error with zero flash write requests.
The 14 reset tests, splash handoff checks, 1024 selector comparisons,
USB recovery and battery tests passed locally. Reset-to-splash-entry
instruction counts fell from 66,917 to 47,382 in the same virtual board
fixture. Instruction counts do not establish physical timing. These changes
were not flashed. tools/boot_time.py records external stopwatch laps without
adding instrumentation to the VITA. Defer physical reboot while the handset
reports low voltage and no external source.

### Battery indicator calibration

- ARM SYS_BATTERY and System 3.1 support local calibration, reset and
  discharge history. See Documentation/battery.md. The ADC and charger
  settings remain independent of the user reference on the microSD.
- make check-battery covers the curve, sampling windows, manual and
  automatic updates, simulated ADC and write failures, and persistence
  across two emulated boots on disposable FAT16. Physical calibration
  and remaining-time accuracy still need on-device validation.

### Paired PAN fallback

- The ARM PAN manager implements opt-in automatic selection of another
  saved peer after a failed BNEP connection or an initial DHCP timeout.
  See Documentation/pan.md for behavior and the local bt fallback switch.
- tests/pan_bonds.py exercises synthetic failures, the BTstack key cache,
  preference retention, timer wrap and persistence on disposable FAT16.
  System's check-fallback drives the switch through the local ARM UI.
  No two-radio physical failover was tested in this change.

### VITA battery replay

- tools/compare_battery.py executes stock conversion code offline on physical
  PiOS ADC traces. See Documentation/battery.md for the NV versus active
  stock calibration discrepancy. No charge control or gauge changes.

### Board battery profile and charge control telemetry

- See Documentation/battery.md for the private opt-in stock RAM conversion
  and read-only CHGR_CTRL0..2. Tested the profile in the signed NOR build
  under Unicorn and checked the default NV build with make check-battery.
  Do not publish a unit-specific calibration in a generic app catalog.

### SC6531E charger observer

- tools/charger_trace.py replays the stock eFuse selector on simulated
  inputs. drivers/power/charger.c observes real ARM ADI and models cycle
  decisions without a write backend. Read /proc/charger and dmesg.
- make check-battery covers faults, time wrap, nonconsecutive CV events,
  recharge and default ARM telemetry. The NOR profile test additionally
  checks repeated reads and the scheduler on injected MMIO. See
  Documentation/battery.md for the evidence and limitations.

### Physical charger trim

- USB-only make check-trim-probe exercises ARM MMIO in Unicorn. On the
  physical VITA, two block 3 reads returned trim 37. CTRL0 was still
  configured for 16. The RAM diagnostic does not change the NOR A/B
  installation or activate charge control. No independent meter reading.

### Integrated trim and current observer

- PAN kernels read the SC6531EFM_AB charger trim once per boot with two
  matching eFuse reads. The observer never applies it. /proc/charger
  distinguishes factory_trim from trim and reports adc4 and conditional
  stock current estimates. See Documentation/battery.md for validity.
- tests/stock_charger.py runs stock Thumb policy against synthetic ADI.
  tests/trim_probe.py accepts a build directory. tests/battery_arm.py
  --stock-profile exercises ADC4 and invalidation on Unicorn. Integrated
  NOR boot and ADC4 have not been tested physically.

### Online A/B updates

- See [NOR updates](vita-reset.md#online-updates-on-a-confirmed-nor-boot).
  Standalone pkg 1.3.0 and the resident CLI handle the kernel after application
  upgrades. Only a confirmed NOR kernel accepts live installs. Keep release
  signing seeds out of the repository and off the device.
- make check-boot-ab runs the real worker with host memory and SD doubles.
  tests/vita_nor.py runs ARM controller operations in Unicorn. Neither test
  proves physical timing, power loss tolerance or PAN stability during writes.
  The installed loader selects the newest confirmed image. Manual rollback
  of a confirmed release retires its final sector after checking the fallback.

### Release identification and terminal output

The NOR kernel retains the loader release at boot for /proc/version, uname
and pifetch. USB and emulator builds keep their development identifier.
Only interactive remote logins print the system summary and optional MOTD.
PAN status goes to dmesg. Pairing prompts remain interactive.
Unicorn covered release retention through slot confirmation, local console
startup and OpenSSH over virtual PAN. This revision needs handset testing.

### SD-backed root and recovery shell

- Current ARM storage contract supersedes historical /sd/PIOS-TMP examples.
  The administrator sees persistent card entries at / alongside kernel mounts.
  /sd remains a compatibility path and the restricted SFTP entry point.
  Keep physical tmp and legacy PIOS-TMP private in that transfer profile.
- Active /tmp selects a marked session under physical tmp. The one-time
  rename requires an owned PIOS-TMP, no PKG and no existing tmp. Preserve
  unrelated directories and use RAM when the destination is foreign.
  /var/tmp persists. /run and writes to /internal remain volatile.
- ARM Unicorn ran the NOR image without media through tty1, ls /, an echo
  redirection into /tmp and cat. Disposable FAT images covered migration,
  legacy packages, quota, session cleanup, reboot, aliases and private files.
  The native simulator is a command subset. No handset installation or
  physical SD migration has been tested for this revision.

### Packed NOR boot

- Sign build-vita/zImage. The raw pios.bin stays available for debugging.
  make vita-kernel uses host liblz4 and writes nor-size.json. See
  Documentation/vita-reset.md for memory layout and offline sector accounting.
- The ARM926 extractor restores the controller and kernel in RAM before
  kernel entry. No change to the installed loader or A/B geometry. On NOR,
  head and tail come from the signed coreutils package. Keep recovery shell,
  pkg and essential file commands usable without SD.
- ARM Unicorn validated extraction, byte identity, confirmation, rejected
  payloads, rollback, no-card login and packaged utilities. Host tests cover
  LZ4 boundaries and A/B fault cases. Physical evidence is limited to older
  NOR readbacks and the existing 12.2.0 boot. The packed build has not run
  on the phone. Do not infer boot speed or physical radio health from it.

### NOR runtime diagnostics

After a successful boot handoff the NOR build enables a 60 s watchdog.
Read [crash diagnostics](crash.md) and collect
`dmesg --previous` as root after a failure. Host storage fault tests and
ARM926 exception injection are covered by make check-crash and make
check-crash-arm. Physical watchdog reload, RAM retention and Codefall
1.1.0 reproduction with this instrumentation remain unverified.
