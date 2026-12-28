# Runtime and persistent scratch storage

PiOS uses two independent filesystems for transient data:

* `/run` is always sparse RAM, including when the card is absent or
  `/tmp` is switched. Its 64 KiB FAT12 geometry is a hard upper bound,
  not an up-front reservation; untouched data consumes no pages. Use it
  for small locks, PID files and rendezvous only. All contents disappear
  on power cycle. FatFs denies a second writer to an open lock file; an
  empty file merely existing is not a held lock.
* `/tmp` prefers the existing guarded, per-mount SD session and falls
  back to the independent sparse 128 KiB RAM disk.
* `/var/tmp` is the actual card directory, created on first use if the
  card passes the filesystem health guard. Its contents survive reboot;
  it never falls back to RAM. Use it for larger work that must survive.
* `/swap` addresses the existing `/sd/swap` file. Both spellings in
  fstab use the same exclusive FD and 8 MiB tier; the administration
  display reports the physical path. Custom `/sd/<file>` swap entries
  retain their original behavior. A second swap file is never created
  by resolving the alias.
* `/lib` maps to the physical `/usr/lib` already provisioned by the
  repository layout. This does not add dynamic linking. `/usr/share`
  and `/usr/lib` are public read-only resources, including for non-root
  callers. The physical `/sd/usr` spelling isn't separate read access.
* Services write to siblings of `/var/lib/pkg`, e.g. `/var/lib/example`;
  the verified package metadata itself, and rename/removal of its
  ancestors, remain protected through both virtual and raw SD paths.

With no account database, root has `/root` and non-root UIDs have
`/home/<decimal-uid>`. Only the matching UID may create its missing
home and read or modify its contents. The home itself cannot be removed
or renamed by that user. `/run/user/0` is prepared on first use;
dropping credentials to another UID normally provisions its 0700 runtime
area. If /run is full the privilege drop still takes effect; once space
is freed, the same UID can retry mkdir of its private runtime area.
Permissions follow the actual credentials, not HOME, XDG variables,
long/short FAT suffixes or a caller-supplied username. Raw card paths
do not expose another route for unprivileged users. The existing
`/tmp/u/<uid>` and `/tmp/g/<gid>` policy is unchanged.

With a legacy ARM build, set `PIOS_ARM_BUILD=build-legacy` and run
`tests/fhs_runtime.py` in the same Python environment as `tests/fstab.py`.
It exercises the actual user ABI with no SD and disposable FAT16 cards.
