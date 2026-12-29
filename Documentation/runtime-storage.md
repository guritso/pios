# Pick the right scratch directory

| Need | Directory | Lifetime and capacity |
| --- | --- | --- |
| A small lock, PID file or rendezvous | `/run` (per-user: `/run/user/<uid>`) | Independent sparse RAM FAT12 volume with **64 KiB total geometry**, not 64 KiB of payload reserved up front. All contents vanish on reboot. |
| Disposable work or package staging | `/tmp` | Normally a new guarded microSD session; otherwise a separate **128 KiB** sparse RAM volume. Use `mount` to see the active backing and quota. |
| Scratch that must survive reboot | `/var/tmp` | Physical card directory, created on demand if the health check passes. No fallback to RAM when persistence is unavailable. |

An empty lock file is not a held lock: the holder keeps a writable descriptor open and FatFs refuses a second writer. Changing `/tmp` does not reset `/run`. PiOS never hides a populated/open RAM `/tmp` behind a newly available card or silently substitutes RAM for a failing mounted card. For guarded SD cleanup and limits see [temporary sessions](temporary-sessions.md); for boot mount selection see [fstab](fstab.md).

Root has `/root`; non-root users have `/home/<decimal-uid>` on the card. A matching user can create a missing personal home or runtime directory and write inside it, but cannot replace its boundary. Dropping UID still succeeds if a full `/run` prevents provisioning: after freeing space, the user can retry creating its runtime directory. The check follows credentials, not `HOME`, and raw `/sd` is not an alternative unprivileged path. See [credentials](credentials-memory.md) and [the path reference](filesystem.md).

[ARM runtime-storage fixture](../tests/fhs_runtime.py) · `make check-fhs` (no physical card).
