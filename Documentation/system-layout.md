# System configuration on the card

PiOS selects **one layout for the whole card**, never the newest-looking file. There is no need to migrate a working unmarked card. Keep it unmarked while either bootable kernel or any card writer only supports the older paths.

| Record | Unmarked (legacy) | Promoted (v3) |
| --- | --- | --- |
| Existing SSH host identity | `/etc/host.der` | `/etc/ssh/host.der` |
| Existing root password verifier | `/etc/ssh.pwd` | `/etc/ssh/password.ver` |
| Preferred PAN gateway | `/etc/nap.mac` | `/etc/bluetooth/nap.mac` |
| PAN fallback preference | `/etc/nap.auto` | `/etc/bluetooth/nap.auto` |
| Old single-peer bond, if present | `/etc/nap.key` | `/etc/bluetooth/legacy.key` |
| Legacy non-PAN credential, if used | `/etc/vita.key` | `/etc/bluetooth/vita.key` |
| TLS/RTC offset (signed minutes east of UTC) | `/etc/tls.utc-offset` | `/etc/tls/utc-offset` |
| Rolling NOR-boot entropy **state** | `/etc/boot.rng` | `/var/lib/pios/boot.rng` |

Paths are defined together in [sysconfig.def](../include/pios/sysconfig.def). Pending PAN target/fallback replacement files move with their primary; per-address bond files already live under `/etc/bluetooth`. Do **not** create a second rolling seed or generate new identities to make a migration pass.

**Unchanged:** `/etc/fstab`, `/etc/pkg.conf`, `/etc/tls/ca.pem`, `/etc/ssh/sshd_config`, `/root/.ssh/authorized_keys`, device/session policies under `/etc/pios` and the service directory/enable markers. The [package-store marker](pkg.md), app settings, personal files and swap do not select system layout.

## Rehearse an offline migration

1. First boot and test a layout-aware kernel with the **original** card layout. Proceed only once **both selectable kernels and all writers** support v3. Stop card writers, unmount cleanly and take a private, verified, up-to-date FAT **partition** backup. Do not use a block device, whole-disk image, card still mounted by the handset, or a backup with an obsolete seed.
2. Build the host adapter and rehearse from the kernel checkout on a separate new working file. `--all-readers-v3` asserts a fact about your installation; it cannot make an old kernel compatible.

   ```sh
   umask 077
   make build/syscfg-fat.so
   trial_dir=$(mktemp -d)
   cp --reflink=auto --sparse=always backup.img "$trial_dir/card.img"
   python3 tools/migrate_sysconfig.py backup.img --image "$trial_dir/card.img"
   python3 tools/migrate_sysconfig.py backup.img --image "$trial_dir/card.img" --all-readers-v3 --apply
   fsck.fat -n "$trial_dir/card.img"
   ```
3. Only after checking the trial, substitute `--mount /path/to/card` for `--image "$trial_dir/card.img"` for a verified, **exclusive offline Linux vfat mount**. Dry-run first. Unmount cleanly and check the offline filesystem. Keep the original backup private.

The [migration tool](../tools/migrate_sysconfig.py) binds the transaction to its source records, stages/reads back files before retiring legacy names and writes the exact `PIOS-SYSCFG3\n` marker at `/etc/pios/syscfg3/READY` **last**. It does not generate credentials or repair FAT. The only service-unit adjustment is the recognized legacy Timesync stdout/stderr path to `/var/log/timesync.stdio.log`, separate from that app's own `timesync.log`.

If interrupted, keep the card offline, retain the transaction directory, and retry with the **same** backup. An incomplete or invalid marker blocks layout selection rather than silently falling back. Divergent files, a mismatched backup or damaged FAT need investigation on a copy. Do not hand-create READY, write both layouts or reuse a stale seed across devices. After promotion an old-only kernel cannot use the card; see the [NOR entropy and recovery guidance](vita-reset.md) if restoring a snapshot.

`make check-sysconfig` uses synthetic records and disposable images; its PAN/SSH phases require the external speedtest fixture. It does not inspect keys from a real handset or prove power-loss behavior of a particular SD card.
