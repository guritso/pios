# Reclaiming expired PiOS temporary storage

The existing exact short-name `PIOS-TMP/OWNER.PIO` must identify the
container. Each newly created `Txxxxxxx` also gets a create-new
`Mxxxxxxx` ownership record outside its writable contents; it binds the
generation to its first directory cluster. The current generation and
previous two numbers are retained. Missing, torn, mismatched or foreign
markers never authorize deletion. In particular, nonempty **and empty**
pre-upgrade unmarked sessions, `PKG`, other siblings and their contents
are not garbage. Archive/inspect legacy sessions separately on a backup.
Neither mounting nor collecting formats, repairs or moves the card.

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

`tests/tmp_reaper.py` exercises the real ARM kernel on disposable FAT16
images: unknown/legacy files and catalog, overlapping FAT ownership,
interrupting collection halfway through a 1 MiB file, an injected write
failure, and recovery of usable space on a completely full card without
hiding files created meanwhile in RAM. Its clean images pass fsck -n.
