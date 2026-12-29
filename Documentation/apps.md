# PiOS applications and local packages

PiOS programs are freestanding little-endian ARM ELF32 executables using the
PiOS syscall ABI, linked at `0x00400000`. A firmware BIN, old VUIF game, or Linux
ARM binary is not an application for this ABI.

| Component | Source | Runtime |
| --- | --- | --- |
| `/bin/sh` | `usr/shell_user.c` | Small ELF. Each terminal starts its own shell. Only `cd`, `exit`, `help`, `run`, and `PATH=…` are interpreted in it. |
| System utilities | `usr/applets.c`, `include/pios/applets.def` | `build/arm/applets.elf`, embedded once. Each alias in `/bin` starts a real user process with its own PID, selecting the utility from the basename of `argv[0]`. |
| Drivers and services | `kernel/`, `drivers/`, `net/`, `fs/` | Kernel tasks, not ELF apps. `ps` lists them; `procs` lists user processes; `/bin/jobs` reports file copies. |
| Native simulator | `usr/shell.c` | Host smoke-test fallback. It does not run ARM programs or emulate their process and foreground ABI. |
| CPU benchmark | `usr/app_bench.c` | Installable standalone ELF with a fixed integer workload and per-process CPU timing on the Vita. |
| Hello and test ELFs | `usr/app_hello.c`, `tests/proc.py` | Hello is a standalone example that is not preinstalled. Test ELFs are not shipped. |

## Command lookup

The default PATH is `/bin`. Bare commands do not try the current directory.
Use `./app` or an explicit path such as `/sd/bin/app`. To set one shell's search
list, enter `PATH=/sd/bin:/bin`; all entries must be absolute. `PATH=` disables
bare command lookup; `PATH=/bin` restores the default. The shell expands variables and passes exported settings to children.
See [sessions](sessions.md). Pipeline syntax remains unavailable.
`run NAME [ARG...]` keeps the old current-directory-first lookup, then `/bin`,
and reports the child's exit status. `run PATH [ARG...]` takes an explicit path.
Quote filenames with spaces. Single quotes preserve literal text. Double quotes allow variable expansion. `echo` and `write` join separated arguments with one space;
quote text to preserve spaces within it.

`help` enumerates the shell commands and current `/bin` entries, including
installed packages. It does not scan arbitrary PATH directories. Use
`help OFFSET` or `ls /bin OFFSET` to continue a paginated listing. A child
inherits descriptors, terminal, and working directory; `cd` changes only
the calling shell. The keypad and each remote ARM shell keep separate
command histories.

## Argument ABI

- On Thumb/ARM entry, `r0` contains `argc` and `r1` points to `argv`, a
  vector of 32-bit user pointers ending in `argv[argc] == NULL`.
  The array and NUL-terminated strings are copied to the new user stack,
  with SP 8-byte aligned. Register r2 points at a NULL-terminated envp vector.
  A program can define `void _start(int argc, char **argv)` and exit with
  `SYS_EXIT`; there is no caller or return address on program entry.
- Existing `SYS_SPAWN` (12) and `SYS_EXEC` (14) accept `r0=path, r1=argc,
  r2=argv`, with the syscall number in `r7`. A path-only caller still
  passes `r1=r2=0` and gets a basename as `argv[0]`. Legacy ELF programs
  with `_start(void)` can ignore the registers. The internal memory loader
  can still start without arguments. Exec replaces the image in the same
  PID only after the new image and argument vector pass validation.
- Provide at most 12 arguments including `argv[0]`, up to 159 bytes per
  string, and up to 512 bytes including all NUL terminators. The vector
  must be word-aligned and both the vector and strings must be mapped.
  Bad pointers return `EFAULT`; wrong shape or vector terminator gives
  `EINVAL`; count or total overflow gives `E2BIG`; a single oversized
  string gives `ENAMETOOLONG`.

## Source and package repository

Standalone installable application source lives in the sibling
`pios-repository/apps/` tree. PiOS keeps its kernel, ABI headers, runtime,
embedded shell/applets and SDK example/fixture ELFs. Override `PIOS_APPS`
when running integration tests from a different checkout location.
Kernel tests build external app fixtures into PiOS `build/` explicitly;
normal application builds use the repository's own `build/` directory.

The legacy `app-catalog` target below remains a development fixture set,
not the signed package source or a release publish. Use the repository
publisher for signed catalogs.

## Install and test from the host

See [package operations](pkg.md) for query, removal, manager rollback,
version metadata and compatibility aliases.

From the PiOS checkout, run `make app-catalog` and `make emulator`. Then,
in either PiOS terminal:

```text
pkg -Sl
pkg -S hello
pkg -Q hello
hello
```

`pkg -S` installs or replaces a package after verification. The manager
reports the installed version, for example `installed /bin/hello 1.0.0`.
Run `hello` to print `Hello from /bin/hello!`.
Use `pkg install NAME` to require a new name and `pkg update NAME` to
require an existing package. Only the manager can override a built-in
command. Run `pkg -S pkg` to update it. On a compatible PiOS build, this downloads the separate
`build/pkg.elf`, replacing only `/bin/pkg` for future invocations. It does
not use an app slot. `pkg version` identifies the active version. An
invalid, interrupted, or canceled download leaves the current version
active. A reboot restores the built-in manager for volatile installs. The compatible kernel and
bridge must be loaded once before using self-update. Verification uses all 32 bytes of each digest.

Each invocation of `python3 tools/packages.py --out build/catalog
hello=build/hello.elf` specifies the entire catalog. Set `PIOS_APP_CATALOG`
in the bridge or emulator to select another directory. Downloads show received
bytes, total bytes, and percentage on both the Vita and the host client.
`pkg list` displays eight hexadecimal digits per digest, shortened to seven
when needed to fit all entries in one 96-byte reply. Transfers use the full digest.
The development catalog accepts four apps and a manager override up to
128 KiB each. Its files live for one session. For a signed source, the
kernel uses available resources and the authenticated repository records.
With a healthy SD-backed temporary mount, verified packages and signed
catalogs live under `/var/lib/pkg`, separate from the boot directory.
Two alternating checksummed installation records track updates and removals.
On boot, the kernel authenticates the catalog for each installed version.
It verifies the entire executable on first read and checks individual blocks
on subsequent reads. Older signed indexes remain on disk. Keep the store
intact. Unmounting releases unused SD registrations. Open readers keep
their generation and prevent unmounting. With RAM-only storage, packages
are volatile. Updates require room for both generations.

## CPU benchmark

Install with `pkg install bench`, or refresh with `pkg update bench`.
`bench` or `bench stress` runs for approximately five seconds of
bench-process CPU time. Use `bench stress 1` for a shorter run, or
`bench 128` for a fixed 128 × 1,024 iterations (1–16384 batches).
Timed stress stops at a bounded instruction budget if the timer stalls.
Use `bench stress forever` for an unpaced load until Ctrl+C (or the
red key on the Vita). Continuous mode reports completed iterations,
elapsed uptime and checksum about once per second. On the Vita, the report includes CPU time,
throughput and the peak measured process CPU share when a valid sample is
available. Timer interrupts return to the board loop about every 4 ms,
so it can still service the display, keypad and Bluetooth, then resume
ready processes. Run the benchmark in one terminal and `top` in another
to observe the load while it is running. The emulator without a timer
fixture validates workload and checksum, but not the physical CPU share.

## Foreground networking

`ping`, `get`, `gsm`, and `pkg` submit and wait in the process that owns
the ticket. The two terminals can wait concurrently. On the same terminal,
wait for the foreground or cancel it before issuing another command. Ctrl+C
interrupts it; on the handset, hold Dial then press 2, or tap the red key.
This drops that PID's tickets, including an incomplete transfer. Work already
started by the host gateway may finish there; PiOS rejects its late reply.

Shell `ping status`, `net result/cancel ID` and `pkg status/cancel ID` are
replaced by foreground output and Ctrl+C. `net` still reports the link.
For programs, `SYS_NET` (30) retains owner-only RESULT and CANCEL and now
offers blocking owner-only `NET_OP_WAIT` (10), with `r0=operation, r1=argument,
r2=out, r3=capacity`; use an eight-digit ID as the wait argument. Process
exit drops its requests.

Use matched versions of the ARM image and the host tools. The authenticated
bridge still uses `@poll`/`@data` and `@pkgpoll`/`@pkg`. A remote foreground
reply may start with ASCII RS (0x1e), followed by `queued ID`. The host asks
`@wait ID` and sees `pending`, `pending\nPROGRESS`, or `done\nOUTPUT`. `@intr ID` interrupts
only that tty's job. A stale or unrelated ID returns `ENOENT`. These
are terminal controls, not a transfer of ownership. The same-user host
console can also suspend and drain [shell jobs](sessions.md).
Completion frames stay inside the bridge.

## Package trust

The authenticated host is the publisher, not a third-party signer. The
host reads only files in a local manifest and checks length and BLAKE2b-256.
The device accepts only matching live tickets, checks ordered chunks,
size, full digest, and the ARM loader, then publishes atomically. On
`pipeline-v1` the encrypted binary payload has an ACK flag, little-endian
32-bit ticket, little-endian 16-bit byte offset and up to 80 data bytes
on the initial pipeline. With `@burst`, the maximum is 448 data bytes
within the negotiated outbound MTU minus 31 bytes. The authenticated
`@pkgmax` response `131072 off32` advertises the larger limit. Files over
64 KiB use frame types 4/5 (no ACK/ACK) with 32-bit little-endian absolute
offsets and two fewer data bytes per frame. An older handset without that
capability keeps the 32 KiB bound and the original frame format.
Update the bridge before adding packages larger than 32 KiB to its catalog.
Cumulative ACKs at half-window intervals let packages refill the window
before it empties.
Slow responses reduce the group size. A failed transfer must be restarted.
Legacy mode carries up to 40 bytes as hex per message.
Invalid or interrupted updates leave a previously installed version intact.
Packages have a separate dispatch lane. No listener, public catalog,
automatic execution, or security sandbox was added. Emulator tests do not
measure physical Bluetooth throughput or validate a handset.

## Standalone bridge benchmark

The kernel build and default catalog do not compile the benchmark. On the host,
run `PIOS_APP_CATALOG="$PWD/build/catalog" make -C ../pios-repository/apps/speedtest publish-dev` to add both packages to the current
catalog. Publishing the default catalog again replaces that manifest.
Run `make legacy-arm` and `make -C ../pios-repository/apps/speedtest check` for the isolated bridge test.

In PiOS run `pkg install speedtest` once per boot. Use `pkg update speedtest`
to replace an earlier version. No reboot is necessary for app-only changes.

- `speedtest` downloads and installs or updates `/bin/linkdata` (32 KiB).
  The app reads the VITA uptime before submission and after completion.
  Its bytes/s include polling, storage, verification and installation.
  The live host estimate uses client elapsed time. It can differ from the
  final ARM measurement. Run `linkdata` to verify the 24 KiB test pattern
  following the executable. Both packages use temporary installation slots.
- With a signed repository, `speedtest catalog` measures one index download
  and signature verification in milliseconds. With the development catalog
  it times 12 identical catalog replies in groups of three.
  Compare only with the same manifest and identical response byte counts.
- `speedtest echo` needs the newer kernel and bridge. It checks 12 messages
  of 80 lowercase letters each, submitted in groups of three using
  `NET_OP_ECHO` (11). The reported bytes/s are per direction over the full
  round-trip interval. All three modes measure application traffic on the
  local bridge. They do not estimate the raw radio rate or internet speed.
