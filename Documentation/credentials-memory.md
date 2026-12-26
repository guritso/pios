# Process credentials, FAT policy and memory pressure

## Launch a process with fewer privileges

The ARM shell and SSH login start as UID 0, GID 0. An ordinary package
launched there also runs as root. To drop privileges for one command, use
numeric IDs. The following example assumes a fresh /tmp volume.

```sh
id
mkdir /tmp/u
mkdir /tmp/u/1000
mkdir /tmp/g
mkdir /tmp/g/20
setpriv --reuid 1000 --regid 20 id
setpriv --reuid 1000 --regid 20 write /tmp/u/1000/test private
setpriv --reuid 1000 --regid 20 write /tmp/g/20/msg shared
setpriv --reuid 1001 --regid 20 cat /tmp/g/20/msg
setpriv --reuid 1001 --regid 20 cat /tmp/u/1000/test
id
```

The second reader gets `shared` and then `EACCES`. The final shell is
still root. `id -u` and `id -g` print the effective IDs.

The kernel stores a numeric UID and one primary GID per process. Fork and
spawn copy them. Exec preserves them. Real and effective IDs coincide.
Set the GID before dropping UID 0. An unprivileged process may only set
its existing IDs. There are no saved privileged IDs, set-ID binaries,
supplementary groups, login database or Linux capabilities.

The kernel checks both signal interfaces against the target UID, including
signal zero. Group requests skip unauthorized targets. The unprivileged
syscall list in kernel/cred.c excludes administrative services, networking
and device ioctls. File checks cover canonical paths before FAT translation,
including both operands of moves and copies and the ELF loader.

Open descriptors and the environment survive according to the usual
spawn and exec rules. A shell redirection happens with the shell's
credentials. Do not redirect a private file into an untrusted application.
Use `restrict` for the separate descriptor-only policy with an empty
environment. Neither command sets a CPU or memory quota.

## FAT ownership

Root provisions the top directories. Names are positive decimal IDs without
leading zeros. Each descendant inherits its area's policy.

| Path | Access |
| --- | --- |
| /tmp/u/UID | Owner and root, 0700 |
| /tmp/g/GID | Primary group and root, 0770 |
| Other FAT paths, including /sd, /etc and /root | Root only |
| /bin | Read and execute |
| /proc/version, /proc/uptime, /proc/meminfo, numeric process status | Read |
| /dev/null | Read and write |

A non-root user can work inside its provisioned area but cannot replace
the boundary directory. The FAT read-only attribute still applies. The
policy uses the virtual mount path, with no on-disk Unix metadata or
per-file chmod/chown. The existing stat ABI has no owner fields.
The /tmp session is fresh at boot even when backed by the microSD.
The rules apply while PiOS mediates access. They do not protect a removed
card or create additional SSH accounts.

## Read memory usage

```sh
cat /proc/memstat
cat /proc/meminfo
cat /proc/1/status
dmesg
```

Use an active PID for status. Each open of memstat captures heap and page
bytes per owner. The sum includes allocator headers and the snapshot itself.
Allocated chunks carry their owner through realloc. Metadata covers the
heap sentinels and free chunk headers. Untagged library allocations go to
other, including allocations internal to third-party networking libraries.
The SSH and TLS rows cover explicitly attributed PiOS allocations.
Pages are billed once, to user mappings, tables, kernel stacks, display
surfaces, filesystem buffers or other. Static BSS, hardware reservations,
file sizes and swapped-out SD bytes are outside the managed RAM total.
Separate commands can observe different usage.

## Out of memory

An allocation first follows the existing clean-page and swap reclaim
paths. Heap exhaustion returns NULL. A failed explicit page request at
the eight-page reserve can return ENOMEM. With zero free frames, an
anonymous allocation may select one victim if that would restore the
reserve and provide the requested frame. A mandatory translation fault
can use the reserve first. With no free frame it needs one reclaimable
page. Neither a malformed address nor an SD I/O error invokes the killer.

Victim selection ranks immediate physical savings, counting resident
user frames and the L2 table. PID 1, login shells, PTY session leaders,
the service supervisor and processes waiting on a specific child are
excluded from selection. A non-root requester cannot select a different
UID. The victim exits with SIGKILL through normal kernel teardown. The
kernel retries once if the requester survived. An unrecoverable fault
still terminates its own process. See the oom log and meminfo counter
for global selections. There are no cgroups or oom_score_adj controls.

Run `make check-core check-mm` for ARM process, policy, allocator and
fault tests. The tests hold physical frames inside the ARM emulator and
use disposable FAT images. They do not stress the phone or the real SD.
