# Run with fewer privileges; inspect memory use

PiOS local and SSH logins start as root (UID/GID 0). Packages launched normally have the caller's credentials, not an automatic sandbox. `setpriv` changes credentials for one command; the parent shell stays root.

```sh
id
setpriv --reuid 1000 --regid 20 id
id
```

The [credential implementation](../kernel/cred.c) has numeric UID and primary GID only. Fork/spawn inherit them, exec preserves them and real/effective IDs agree. Set the GID before dropping root when using syscalls directly. A non-root process cannot restore root or switch to another ID. There are no set-ID files, supplementary groups, capabilities or extra SSH login accounts.

## What a non-root process can access

| Scope | Policy |
| --- | --- |
| `/home/UID`, `/run/user/UID`, `/tmp/u/UID` | Private to the matching numeric owner and root. Under `/tmp/g/GID`, primary-group members and root can share files. Boundary directories cannot be replaced by their users. |
| `/bin` and its aliases; `/usr/share`, `/usr/lib` | Readable resources; the caller still needs a compatible executable. |
| `/proc/version`, `/proc/uptime`, `/proc/meminfo`, numeric process status | Readable diagnostics. `/dev/null` permits reads/writes. |
| Other card files, device controls, package/network administration | Not granted simply because a user can start a process. The [VFS policy](../fs/permission.c) operates on canonical paths; a raw `/sd` alias does not grant new access. |

These rules mediate access **through PiOS**, not to a removed FAT card. There is no persistent per-file chmod/chown. Numeric IDs in ownership paths have no leading zeros. Root can provision private or group scratch under [the active /tmp](temporary-sessions.md). Signals to other users are checked separately.

Already-open descriptors matter: a shell opens redirections with *its own* credentials. Do not redirect a privileged file into an untrusted app. The resident shell's `restrict COMMAND` is a separate descriptor-limited policy with an empty environment, not a memory/CPU quota.

## Memory pressure

Use `cat /proc/meminfo` for totals, `cat /proc/memstat` as root for heap/page attribution, and `cat /proc/1/status` (or another live PID) for a process. Each memstat open takes a snapshot. Managed heap/page accounting includes allocator metadata; it does not include static BSS, hardware reservations, file lengths or swapped-out bytes. Unattributed third-party allocations appear under other.

The kernel first tries clean executable-page reclaim and available [swap](fstab.md). An allocation may return `ENOMEM` instead of consuming the eight-frame emergency reserve. At zero free frames, certain anonymous allocations or mandatory translation faults may kill one eligible process with SIGKILL if it can immediately free enough frames. Selection counts resident user pages and the L2 table, not SD swap. PID 1, login shells, PTY session leaders, the PAN user-service supervisor and processes waiting for a specific child are excluded; non-root requesters cannot select another UID. Invalid addresses and I/O errors are not global OOM events. Check `dmesg` and the meminfo OOM count.

[Reclaim and process tests](../tests/proc.py) · [Anonymous reclaim](../tests/anon_reclaim.py) · [Account tests](../tests/credentials.py). `make check-core check-mm` exercises the ARM emulator, not a handset stress test.
