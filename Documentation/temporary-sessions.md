# How microSD /tmp is reclaimed

Use `mount` to see whether `/tmp` is backed by RAM or a PiOS-owned directory on the card; SD-backed output includes `quota=used/limit`. `df` counts the underlying card only once. For data that **must survive reboot**, use `/var/tmp` instead.

## What PiOS owns

PiOS uses the physical `tmp` directory only with an exact `OWNER.PIO` marker; it will not adopt an unrelated directory. A legacy `PIOS-TMP` may be renamed only when its ownership is valid and no `PKG` entry exists. It never merges two containers or relocates an existing legacy package store.

Each new `Txxxxxxx` session has a separate create-new `Mxxxxxxx` record bound to its first directory cluster. The current generation and previous two numbers are retained. Older **unmarked, foreign or ambiguous** entries are never automatically deleted, even if empty. Keep a backup if you need to inspect old sessions.

## Quota and low space

- The active session is charged by allocated clusters, including directory growth. Its cap is the smaller of **32 MiB or one eighth of the volume's usable clusters**. Truncating/removing data refunds clusters; an ordinary supported file export refunds only after the rename commits. Directory imports/moves across the boundary are refused.
- Scratch leaves **eight free clusters** for persistent writers; it does not reserve them in a file. Idle probes and writers share a cursor. A queued copy can yield before reading the next block. A synchronous writer can finish the remaining circular search, at most one pass since mount or the last free. A long occupied run can therefore add latency. The FAT32 FSInfo counter is a hint. A nonempty write may be partial when the quota or the usable space runs out. Persistent writers can fill the card themselves.
- If a fresh SD session cannot be allocated, RAM `/tmp` remains usable. PiOS will not hide live RAM files if collection later frees space; an explicit mount can retry when RAM scratch is empty and idle. A failing *mounted* SD session is not silently replaced.

## Free space on the card

On ARM, the first `df` or `df -h` after a FAT32 mount counts the FAT in the background. Terminal and pipeline callers sleep until the count is ready. The original nonblocking `SYS_DISKS` modes still return scan progress to applications. The physical board reads one FAT sector per scheduler pass, so a large card can take time. Other processes can keep working.

The counter follows allocations and releases in the part already visited. For sectors yet to be scanned it uses the latest FAT window, including dirty entries. Data writes leave progress intact. A remount starts a fresh count. The separate cleanup audit below still invalidates its ownership proof on a write.

## Why cleanup may be deferred

Before deleting an eligible marked session, PiOS audits FAT allocation ownership without reading file contents. Matching mirrors alone are insufficient: two names can own the same chain after a torn rename. A windowed bitmap (up to 16 KiB) checks for orphaned or multiply-owned allocations; card writes restart an incomplete proof. Unsupported metadata, insufficient memory or audit depth beyond 12 levels disables deletion rather than attempting repair.

The collector processes at most one entry or eight chain links per turn. It keeps entries it cannot prove safe, including locked files, unsupported names/attributes and scratch trees beyond its four-level descent limit. Ownership markers are removed last. After interruption the next boot must revalidate what remains. These guards cannot make a sector write atomic on every SD controller. If media checks fail, keep a verified offline partition backup and diagnose a copy; do not force cleanup on the handset.

[Quota tests](../tests/tmp_quota.py) exercise shared quotas, exact refunds and reserve space. [Reaper tests](../tests/tmp_reaper.py) cover unknown entries, overlapping or orphaned chains, interrupted cleanup and full FAT16/FAT32 media on disposable images, not physical performance. [Free-space tests](../tests/fat_space.py) check fragmented staging, queued copying and a stale zero FSInfo count. All run under `make check-fhs`.
