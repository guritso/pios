# Reclaiming expired PiOS temporary storage

On a checked microSD, PiOS uses the physical `tmp` directory. If absent,
an existing short-name `PIOS-TMP` directory can be renamed in place only
when its exact owner marker validates and no `PKG` entry exists. A legacy
package store must remain reachable by its old path. An unrecognized old
directory stays untouched. An existing foreign `tmp` forces the RAM fallback.
Rolling back to an older kernel can recreate `PIOS-TMP`. PiOS never merges
two existing containers.

The exact short-name `tmp/OWNER.PIO` must identify the
container. Each newly created `Txxxxxxx` also gets a create-new
`Mxxxxxxx` ownership record outside its writable contents; it binds the
generation to its first directory cluster. The current generation and
previous two numbers are retained. Missing, torn, mismatched or foreign
markers never authorize deletion. In particular, nonempty **and empty**
pre-upgrade unmarked sessions, `PKG`, other siblings and their contents
are not garbage. Archive/inspect legacy sessions separately on a backup.
Mounting and collection never format or repair the card.

An eligible marked session triggers a background **read-only allocation
audit**, not a prerequisite for boot or for serving /tmp. Starting from
the actual FAT12/16/32 root, it visits directory sectors and walks file
chains without reading file data. A windowed bitmap (at most 16 KiB,
released afterwards) proves each allocated data cluster has exactly one
reachable owner; final comparison permits bad clusters only when not
referenced. This catches a torn FAT rename where a persistent file and a
scratch file share a chain even though both FAT mirrors match. Multiple
windows cost more passes rather than more memory. Concurrent card writes
restart an unfinished proof. Simple volume-geometry, health flag and
on-access mirror checks still apply. Unusual metadata, insufficient RAM,
or an unsupported directory depth (>12 levels including the volume
root) means **no automatic deletion**, not an attempted fix.

The collector visits at most one scratch directory entry or eight file
chain links per scheduler turn; large expired files are trimmed and synced
in bounded batches. Its scratch descent is at most four levels and it
retains unusually large directories, unsupported names, hidden/system/
read-only entries and locked objects. It never follows a directory whose
`.` and `..` point somewhere else. A reset loses progress but not the
ownership evidence: the next boot revalidates the card and resumes from
the remaining entries. Markers are removed last. Unlike a journaled
filesystem FAT cannot guarantee an intact allocation table across a
physical interruption inside a sector write; on inconsistent media the
collector stops, logs the reason and requires offline checking, not
forcible cleanup.

If a full card cannot supply a new session, /tmp remains usable in RAM
while the collector can reclaim old proven allocations. PiOS does not
switch out a populated/open RAM /tmp afterwards. An explicit mount
retries safely when it is empty and idle. An I/O fault on an already
mounted SD /tmp still never silently switches its backing.

On SD, each active session, including its directory, is charged in
actually allocated clusters. The limit is **32 MiB or one eighth of the
volume's usable data clusters, whichever is smaller**. `mount` shows
`quota=used/limit` for the active session. `df` reports the backing card
once, not a second copy of the same physical capacity. Directory growth
counts as well as file data, regardless of how many files or writers a
process uses. A truncate/unlink refunds those clusters; renaming an
ordinary staged file out to the persistent package store refunds its
charge only after the rename succeeds. Directory moves or imports
across the session boundary are refused rather than accidentally
adopting an unrelated tree. Installing signed packages still requires
enough *actual* workspace and persistent free space.

Scratch also leaves **eight genuinely free clusters** available to
persistent writers (4 KiB with 512-byte clusters, 256 KiB with 32 KiB
clusters). It does not preallocate a reservation file or trust a stale
FSInfo free count. To allocate scratch FatFs must find a ninth free
cluster. A bounded foreground probe and incremental idle probes search for
them, parking after a full pass until another free occurs. A fragmented
volume may temporarily return ENOSPC while probing. Nonempty file writes
return a positive partial count or ENOSPC, not false success or a zero-byte
retry loop. A persistent writer can still fill the card independently.

`tests/tmp_quota.py` uses the real ARM file syscalls to fill two files in
one quota, preserves a persistent 4 KiB write even with a nearly-full
FAT12 card, then proves exact refunds on truncate and the normal export
path. `tests/tmp_reaper.py` exercises the real ARM kernel on disposable FAT16
images: unknown/legacy files and catalog, overlapping FAT ownership,
interrupting collection halfway through a 1 MiB file, an injected write
failure, and recovery of usable space on a completely full card without
hiding files created meanwhile in RAM. It also checks an 80 MiB FAT32
image with 512-byte clusters, spanning two ownership windows: a lone
allocated orphan high in both FAT copies blocks deletion; removing only
that injected fault lets the next boot reclaim the expired session.
These are emulated scheduler turns, not handset performance results.
Clean images pass `fsck.fat -n`.
