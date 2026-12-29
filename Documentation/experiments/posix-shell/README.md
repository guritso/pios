# Native POSIX shell port investigation

**Experimental native Dash 0.5.12, not the default PiOS shell.**
The isolated ARM/PAN port executes upstream Dash and passes 54 tested shell
features; genuine private processes, syscall-backed libc and dynamic startup
vectors are implemented. It is not a full POSIX-conformant OS release.
The resident PiOS /bin/sh remains unchanged. The validated generic kernel
APIs are now integrated in master; the Dash port remains a separate package.
The patch files below preserve historical candidate diffs and are not meant
to be reapplied to the current master. Some carry historical references to
the unverified audio driver, which is not integrated. See the latest
candidate, package-launch validation and remaining limitations below.

## Candidate and provenance

Dash 0.5.12, the compact Almquist-derived POSIX shell used by Debian.
Source: https://deb.debian.org/debian/pool/main/d/dash/dash_0.5.12.orig.tar.gz
SHA-256 `6a474ac46e8b0b32916c4c60df694c82058d3297d8b385b74508030ca4a8f28a`.
Upstream original tarball and unchanged unpacked source (including COPYING)
are retained locally. Canonical upstream repository:
https://git.kernel.org/pub/scm/utils/dash/dash.git

Host baseline (Arch x86-64, not ARM): configure --disable-libedit
--disable-nls, make; 116694 bytes text, 4832 data, 11568 BSS. The host
dynamically links libc; these sizes are not an ARM/RAM estimate.
`python conformance.py host/src/dash` passed 30/30 independent feature
witnesses covering expansions, quotes, loops, functions, case, subshells,
command substitution, pipelines, redirection, here-documents, globbing,
job waiting, and exit traps. This is a sanity suite, not POSIX certification.
`host-imports.txt` is the actual undefined symbol inventory from that
binary (host libc symbol names are not the proposed PiOS ABI).

## Initial ABI gap analysis (historical baseline, before the port)

| Shell capability | Existing PiOS primitive | Necessary correct work |
| --- | --- | --- |
| Execute binary / spawn | SYS_SPAWNVE, SYS_EXECVE | libc errno/status adaptation, preserve argv/env, ENOEXEC script semantics |
| Subshells, shell functions in pipelines, command substitution | none for cloned process state | generic fork; upstream dash jobs.c directly calls fork and vfork |
| Reap jobs | SYS_WAITPID accepts -1 or positive pid and only WAIT_NOHANG | POSIX wait status packing, stopped/continued/group selection; adapt dash wait3 to generic waitpid where possible |
| File redirection, directories | open/read/write/close, lseek/getdents, dup/pipe | POSIX errno and flag translation, fcntl F_DUPFD/F_GETFD/F_SETFD/F_GETFL/F_SETFL, stat/lstat/fstat/access and directory stream libc |
| Job control | SYS_JOBCTL, process group and tty ioctl | general setpgid/getpgid and tcsetpgrp/tcgetpgrp; avoid assumptions based on current is_shell flag |
| Signals/traps | SYS_KILL, SYS_SIGACTION, SIGRETURN | query/restore sigaction, atomic masks, sigsuspend, correct handler frames and pending semantics |
| Heap | SYS_ALLOC_PAGE | bounded allocator, eventually page deallocation or VM ranges; standard errno and heap limits |
| Users/ownership | FAT volumes with no Unix permission model | document actual ownership/mode limitations; implement real policy before claiming chmod/access/umask semantics |
| Character/string/parser runtime | existing minimal user_rt.c | genuine libc components, including setjmp/longjmp, fnmatch, formatting, errno, locale-independent ctype, time conversion |
| argv/env/FD/resources | fixed caps: 12 args, 512 arg bytes, 16 env entries, 384 env bytes, 16 FDs, 64 user pages | inspect and replace arbitrary limits with resource-accounted allocation where appropriate; conformance check |
| Builtin/external commands | partial applets | independently test required POSIX utilities (language support alone is not full OS utility conformance) |

## Fork implementation prerequisites

A genuine generic process clone is the critical path, not parser changes.
Existing process objects have a separate L2 table, a user page registry with
VA/protection, kernel stack/trapframe, pending signals, cwd, descriptors,
pgid and job state. Existing fd_inherit is **spawn/exec-style**: discards
FD_CLOEXEC and exclusive descriptors. Fork must preserve close-on-exec
descriptors and their flag until exec; shared open-file-description references
must be retained. Exclusive devices need explicit generic inheritance rules.
Do not use current spawn_image or call fd_inherit unchanged.

For a first implementation: allocate child process, kernel stack and L2;
copy every readable resident logical page at the same user VA, preserve
protection, restore or duplicate swapped pages safely without evicting source
during the copy, roll back all allocations on failure, copy only relevant
parent metadata, inherit ordinary FDs with proper references, copy trapframe
with child's r0=0 and parent's r0=child PID, copy signal dispositions/mask
with no inherited pending signals, retain cwd and pgid, publish child only
when fully initialized. Don't clone an active kernel stack or blindly memcpy
struct proc. Kernel pages cannot be shared as writable child mappings.
Later COW can optimize memory (4 MiB total), but must correctly handle ARM9
MMU faults, swap, write permission, refcounts and exec/exit.
Do not implement fake fork by launching a fresh executable or claiming
vfork is a safe alias to existing spawn. For dash, patch out vfork optimization
only after actual fork semantics exist, with corresponding upstream test.
Test child memory isolation, identical VA, FD sharing, inherited CLOEXEC,
nested fork, exec reset, signals, process groups, exit/wait, resource failure,
swap preservation, and full cleanup in ARM before physical use.

## Isolated ARM allocator experiment (implemented, tested)

`allocator.c` exports malloc/free/calloc/realloc using the real PiOS
SYS_ALLOC_PAGE syscall. It maintains sorted blocks and coalesces adjacent
virtual spans across pages; no fixed allocation pool, no fake RAM. The
current ABI has no page-unmap syscall, so freed heap storage is reusable
within the process but pages are retained until process termination.
This is a first component, not a complete libc: standard errno integration,
alignment contracts and production malloc stress/fragmentation remain.

Build probe:
```
clang --target=arm-none-eabi -fuse-ld=lld -Os -mthumb -march=armv5te   -ffreestanding -fno-builtin -nostdlib -fno-pie -fno-stack-protector   -fno-unwind-tables -fno-asynchronous-unwind-tables -Wall -Werror   -Iinclude -Iusr -Wl,-T,arch/arm/user.ld -Wl,-e,_start   -Wl,--gc-sections -Wl,-z,max-page-size=4096   lab/posix-shell/allocator.c lab/posix-shell/allocator_probe.c   usr/user_rt.c -o lab/posix-shell/allocator-probe.elf
```

`allocator_arm.py` runs this ELF on the actual ARM emulator using the
independent session-handoff build, a disposable FAT image, and verified
output file. Cross-page allocation, realloc preservation, zeroing,
reuse and oversized request rejection passed. No physical hardware changes.

## Original implementation roadmap (historical)

1. Implement and test generic fork + fork descriptor lifetime (not app-specific).
2. Introduce standards-aligned libc syscall wrappers and POSIX status/signal/job APIs.
3. Cross-compile unchanged dash parser and adapt only platform boundary code.
4. Run this feature witness suite in ARM against a genuine native dash ELF,
   add upstream or independent strict POSIX shell conformance tests.
5. Measure heap/page consumption (nested forks/pipelines), run existing
   native TTY/PTY/SSH/desktop regressions, then evaluate replacing /bin/sh.

## Isolated generic fork baseline (implemented, ARM-tested)

The first implementation of eager address-space copy is in
`fork-baseline.patch`, based on the dirty working-tree snapshot recorded
in `SNAPSHOT-HEAD`, `SNAPSHOT-TIME`, `SNAPSHOT-DIFF-STAT` and
`SNAPSHOT-BASE-SHA`. The separate `fork-snapshot/` tree is ignored by Git;
the patch is reviewable without changing the live source tree.
Kernel image `fork-snapshot/build-legacy/pios.bin` SHA256
`4d1a38d6dab8fdec293b088c94abe1f43278cf9526395f9ef13f869845773f99`.

The new syscall 67 clones actual logical user pages, preserving VA and
protection, copies the trapframe (child r0=0, parent receives child PID),
preserves cwd/tty/pgid and signal dispositions, and inherits ordinary FDs
with shared open-file offsets and CLOEXEC flags preserved. The latter close
only on a future exec. Pending signals and process execution bookkeeping
are not cloned. The new process is published only on full success. Swapped
pages are loaded from their source slot without consuming the parent's slot
or remapping/evicting the source. Fork currently rejects exclusive-device
FDs with EBUSY instead of silently dropping them or sharing device ownership.
It uses eager page copying, not COW, and is deliberately an isolated baseline.

Real ARM probe `fork_probe.c`, `fork_exec_probe.c` and harness
`fork_arm.py` passed:
- global and stack memory isolation, original values copied into child;
- real PID/0 fork return, preserved group and tty;
- child exit status 23, wait and reaping, process count returns to one;
- inherited close-on-exec descriptors usable before exec and correctly
  closed after exec; a non-CLOEXEC descriptor survives;
- read-only FD rejects writes; shared file offsets verified by exact
  on-disk contents ABC; inherited pipe writer/reader data and EOF;
- exclusive input FD fork rejection;
- explicit emulator fault injection at the fourth page allocation,
  fork returns ENOMEM, parent memory and FD retained, exact free-page
  count restored before a succeeding fork, final process count one.

Fault injection affects only the emulator test's nominated allocation;
it does not manufacture success or modify the release source. Actual
kernel rollback is exercised. Swapped-page clone implementation has not
yet been validated in this test; no PAN build, physical boot, full POSIX
wait status, process group/signal-mask API, or actual dash ELF is claimed.

Reproduce on an independently copied source snapshot matching the base
hashes, apply patch -p1, make legacy-arm; compile both witness ELFs using
the existing ARM freestanding user flags, then run from PiOS repo root:
```
PIOS_ARM_BUILD="$PWD/lab/posix-shell/fork-snapshot/build-legacy" \
 TMPDIR="$PWD/build/session-test-tmp" uv run --no-project --with unicorn \
 --with pynacl --with pyfatfs --with 'setuptools<81' python -B \
 lab/posix-shell/fork_arm.py
```

## Native Dash: dynamic-MMU and PAN candidate (22 December 2026)

The previous fixed-page snapshot remains untouched. `dynamic-snapshot` was
copied from the dirty main source at HEAD 53c41716f3edbb3c4364436734b21b8291cb2128
with dynamic 4 MiB user VA mapping. All touched base files still matched the
live main tree at review time. `posix-kernel-review.patch` is the complete
reviewable kernel diff against that source; `patch -p1 --dry-run` at main root
passed without modifying it. `dynamic-baseline.patch` and
`process-stage.patch` retain separately staged revisions.

The candidate preserves the resident /bin/sh and native login/profile code.
Dash is an optional independent, package-compatible ARM ELF.

- `review-candidate/pios-pan.bin`: 532940-byte PAN candidate, see SHA256SUMS.
- `review-candidate/dash.elf`: 112056-byte stripped Dash 0.5.12, one aligned
  PIOSV:0.5.12 record, 104364 B text, 1016 B data, 3332 B BSS.
- Both are copied out of mutable build outputs; not signed, published, queued,
  installed or flashed. Main source remains untouched.
- Actual ELF architecture ARMv5TE Thumb-1; no VFP architecture/ABI. Newlib
  ARMv4T Thumb/nofp and GCC libgcc Thumb/nofp archives, verified final merged
  ELF attributes. Exact Debian URLs/hashes in toolchain-fetch.sh and
  toolchain-sha256.txt; upstream licenses in licenses/. GCC 14.2 runtime
  exception and GPLv3 included separately (Debian copyright describes packaging).
  No binary archive was installed on Arch.

### Build and validation

1. Prepare upstream Dash source and host generator build as above; unpack the
   pinned matching Newlib development headers, libc and libgcc with
   `sh toolchain-fetch.sh` (only if not already unpacked).
2. Apply the kernel review patch in a separate snapshot of matching source
   and build legacy-arm / arm. The tracked scripts expect its path
   `lab/posix-shell/dynamic-snapshot`.
3. `sh prepare-native.sh` regenerates target builtins, applies only the
   necessary real-fork adjustment and explicit unsupported umask diagnostic,
   compiles all 32 upstream C translation units and links real Newlib/libgcc.
   Newlib internal stdio syscall wrappers use its unmodified ABI, whereas
   Dash-facing stat uses wide inode/offset types. No unresolved strong imports.
4. From the repo root use PIOS_ARM_BUILD=.../dynamic-snapshot/build for PAN
   or .../build-legacy for legacy. Run dash_arm.py, dash_conformance_arm.py,
   dash_extended_arm.py, dash_pty_arm.py, and tests/proc.py with the same
   Unicorn/FAT fixtures as earlier. The PTY probe source is dash_pty_probe.c,
   compiled like fork_probe.c against snapshot headers.

PAN: 30/30 baseline witnesses and 19/19 extended independently exec'd
witnesses passed (49/49). True upstream grammar, fork, nested subshells,
signal trap/ignore, pipeline, heredoc, IFS, redirection, glob, script source,
exec, background jobs, exit/status, arithmetic and floating-point printf.
Actual private PTMX interactive shell accepted pipeline and background job
status and exited 23; all 514 free pages returned, one login proc remained.
Existing PAN process regression suite 16/16 passed including 280 dynamically
allocated anonymous pages, >320 KiB ELF and allocation rollback, >1 MiB
multi-section ELF, MMU isolation, signal delivery, preemption and legacy ABI.

### PAN kernel stack regression

Initial PAN candidate exposed a real overflow while executing the status
redirection after a subshell: disk_read SVC stack SP 0x14180e70 was 400 B below
process kernel stack base 0x14181000, overwriting saved user r4/r5 on adjacent
0x14180e84. The overwritten AST pointer caused SIGSEGV in evalcommand.
Memory writer traced to kernel disk_read stores, not hypothesized from a
fault alone. PAN LTO dispatcher used 1892 B plus fd_open 1220 B and FatFs
f_open 580 B before deeper FAT calls. Independent syscall families and a
separate noinline SYS_OPEN call path remove unrelated scratch frames without
increasing stack size. On corrected PAN all 30 cases passed with disk-stack
watermark instrumentation: 1822 samples, minimum 560 B above the bottom
of the same 4 KiB kstack. This measures actual paths, not a universal stack
proof; stronger MMU guards or scheduler-stack redesign remain follow-up.

### Explicitly incomplete requirements (no full POSIX claim)

- Internal shell parameters >12 work, but an actual 13-argument external
  invocation of Dash and a child environment with 22 exported variables both
  return 126/E2BIG due current kernel startup bounds (PROC_ARGC=12, aggregate
  argument 512 B, PROC_ENVC=16, aggregate environment 384 B). A true fix
  is dynamic startup vectors/strings charged to physical pages, validated
  pointer traversal and exact stack image sizing with transactional
  exec/spawn rollback; not larger fixed arrays. Current path length is tied
  to VFS/FAT and should not be presented as shell grammar.
- FAT has no persistent Unix permission metadata: umask returns an explicit
  error (status 2) rather than silently succeeding. Upstream optional ulimit
  is excluded until genuine rlimit enforcement. getgroups reflects the
  single-root-account model; no supplementary groups. wait3 supports NULL
  rusage (Dash's actual usage); non-NULL explicitly ENOTSUP. Full POSIX
  signals, session/reparent semantics, permissions and job edge cases need
  independent review. Device-exclusive descriptor fork fails EBUSY rather
  than duplicating ownership. Existing FD fixed limit constrains long
  pipelines; ordinary file/pipe descriptions and offsets are genuinely shared.
- Legacy touch only accepts one operand: glob witness creates two actual
  files using : > file rather than attributing external utility restriction
  to shell syntax. Child environment witness invokes actual /sd/dash.elf,
  not default legacy sh.
- Eager fork copies private pages; COW and independently tested swapped
  child pages remain future optimizations. No physical hardware or network
  throughput claim. The ARM evidence is a feature witness set, not a POSIX
  certification or release.


## Dynamic argv/env candidate

The first review-candidate remains read-only and byte-identical. The second
review-argv-candidate is also read-only (533548-byte PAN image and 112056-byte
standalone Dash ELF; SHA256SUMS in that directory). The complete combined
source patch is posix-kernel-argv-review.patch, including the updated kernel
pointer-validation test. Dry-run against current main passes with TMPDIR
on the project disk; it has not been applied. The original dynamic-argv
increment is separately available as dynamic-argv-stage.patch.

Generic kernel preparation now uses independent growable argv/env byte
buffers, with no PROC_ARGC, PROC_ARG_BYTES, PROC_ENVC or PROC_ENV_BYTES
references in kernel/proc.c. Pointer count, sum of text/vector bytes,
NULL termination, mapped-page traversal and arithmetic are checked against
the actual 4 MiB user VA and physical heap before copying. Multi-page stack
layout is sized using actual startup bytes plus the original runtime reserve;
argv/env vectors and their strings are written to the new image's physical
pages before exec commits. Copy/loader/allocation errors discard the new
image and startup buffer, preserving the old process and its descriptors.
The existing minimum stack reservation remains for executable runtime
frames, not a quota on argument bytes. Legacy resident shell still has its
own parser/editor/env buffer constants, which are not kernel exec limits.

Actual ARM tests on both legacy and PAN executed the previously rejected
external 15 arguments and 22 environment variables, as well as 6000-byte
argument, 7000-byte environment value and 100 external arguments. 54/54 total
shell witnesses (30 baseline + 24 extended). Raw argv_arm.py probes verify
65 args and 25 env entries, cross-page string data, NULL terminators,
malformed pointer/array errors, failed invalid-image exec, third-page
allocation failure rollback, preservation of CLOEXEC descriptors on failure,
closure on successful spawn/exec and exact page restoration. PAN process
regressions 16/16. Private PTMX interactive Dash pipeline/background/job
status/exit and page reclamation 514/514. Signed package native CLI launch passes (427 block hashes, 218552 hashed
bytes, actual /bin/dash output and proc_count=1). At the emulator-only 20M
instruction schedule ceiling, observed 377 hashes and sequential ELF
load offset 81920; the test uses a bounded 32M instruction ceiling only
for this measured signed launch. No verification was skipped and no
production timeout was changed. Full signed desktop fixture also passed:
actual /etc/pios/session.conf startup showed boot rows then desktop pixels
without a text flash, the default resident sh in graphical PTMX ran the
signed Dash child, and SOS+OK, kill/fg recovery and separate tty2 stayed
functional. Use signed_cli_arm.py and signed_desktop_arm.py from repo root. TinyStories actual
ARM/PAN token sequences, including prompted model, match host exactly;
pages restored 514/514. The 1.1 MiB mapped ELF regression also passed.

### Before replacing default resident sh

1. Preserve a generic TTY session-leader role separate from the existing
   is_shell legacy job-control/readcmd behavior. A selected normal shell
   must have the same controlling TTY, session and process-group ownership,
   but waitpid and tcsetpgrp use general POSIX semantics, not legacy grouped
   wait or special foreground capture. A fork never inherits the session
   leader ownership flag.
2. Add shell selection at login/PTY/SSH through a generic account/session
   configuration (a validated executable path, e.g. root's login shell,
   not hard-coded Dash-specific kernel logic). Retain embedded /bin/sh as
   recovery, fall back if selected binary is missing, cannot be verified,
   or fails to start; avoid silently replacing a running session. Launch
   interactive, login and -c modes consistently, preserve environment.
3. Generic input: local console keypad produces bytes on the canonical
   line discipline and routes Ctrl+C/job-control signals by actual
   foreground PGID. Preserve the resident SYS_READCMD editor only for the
   legacy shell. A standard shell prompt is normal output, not a
   Dash-specific special string or syscall. Explicitly validate native
   physical console multitap, history/editor, completion, backspace, raw
   and full-screen modes; upstream compact Dash lacks libedit history and
   line editing, so this needs a real general terminal/editor path.
4. Move login MOTD and optional desktop seat startup into generic
   userspace session startup (init/login manager or profile, not an
   executable-specific special case in kernel). Keep boot logs, no
   desktop flash and recovery semantics. Ensure the selected shell is
   usable before changing defaults; graphical terminal PTMX and SSH must
   use the same selected executable. Default unchanged until checks pass.
5. Validate signed optional package execution, real PAN/SSH/SFTP,
   physical Vita keyboard/console/profile/desktop handoff and jobs +
   disconnect cleanup. Tests are evidence for these features, not
   complete POSIX certification: remaining fixed fd/pipe/open object
   capacities, permission-model and umask/ulimit, reparent/session and
   fuller signal/job semantics remain separate work.
