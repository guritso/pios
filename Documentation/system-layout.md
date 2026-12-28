# System configuration on a PiOS card

The kernel uses **one authoritative layout for the whole card**, not
"whichever file has the newest time". FAT timestamps may be unset. The
package-store marker `/var/lib/pkg/V2.READY` belongs to a different subsystem
and does **not** select the system configuration.

| Purpose | Unmarked card (including 12.0.x rollback) | Promoted card |
|---|---|---|
| SSH server's existing DER host key | `/etc/host.der` | `/etc/ssh/host.der` |
| Existing salted root password verifier | `/etc/ssh.pwd` | `/etc/ssh/password.ver` |
| Preferred Bluetooth PAN gateway | `/etc/nap.mac` | `/etc/bluetooth/nap.mac` |
| Allow fallback to another paired peer | `/etc/nap.auto` | `/etc/bluetooth/nap.auto` |
| Old, single-peer bond import (if present) | `/etc/nap.key` | `/etc/bluetooth/legacy.key` |
| Legacy non-PAN Bluetooth login credential, if used | `/etc/vita.key` | `/etc/bluetooth/vita.key` |
| Signed minutes east of UTC for TLS/RTC | `/etc/tls.utc-offset` | `/etc/tls/utc-offset` |
| Rolling NOR-boot entropy state, **not** configuration | `/etc/boot.rng` | `/var/lib/pios/boot.rng` |

Interrupted target/fallback replacement names (`nap.tmp`, `nap.bak`,
`nap.anw`, `nap.abk`) move with their primary; existing per-address bond
files stay under `/etc/bluetooth`. The ARM PAN selector, first-boot USB
provisioning, Linux card tool, SSH server, TLS client, NOR seed consumer
and legacy channel agree on this selection. Neither boot nor migration
generates replacement credentials. USB provisioning refuses a partial or
different identity. The desktop emulator uses temporary credentials only
on its **own disposable copy** of a supplied card.

**Do not move** `/etc/fstab`, `/etc/pkg.conf`, `/etc/tls/ca.pem`,
`/etc/ssh/sshd_config`, `/root/.ssh/authorized_keys`, `/etc/pios/`
battery/audio/display/session policies, or the service definitions and
.enable markers under `/etc/services`. These already have the intended
semantics. Account profiles, Desktop settings, the package database, swap,
old package payloads and all unrelated SD files are outside this tool.

## Safe deployment and rollback

1. Install and test a layout-aware kernel **without migrating the card**.
   An unmarked card continues to boot and use the same files with both
   the old and new kernels. In particular, there is no second seed to replay
   and a rollback sees the latest saved peer/settings. Use this mode while
   either bootable slot or an external writer still understands only the old
   layout. Do not point tools at a card simultaneously mounted by the handset.
2. Only after **both** selectable kernels and all card writers support v3,
   cleanly unmount and take a private, verified, offline FAT **partition**
   backup. Retain it separately. The migration never repairs FAT mirrors or
   approves a flash/reboot. Do not pass block devices or whole-disk images.
3. From the PiOS checkout, test on an independent disposable image:

   ```sh
   umask 077
   make build/syscfg-fat.so
   cp --reflink=auto --sparse=always backup.img trial.img
   python3 tools/migrate_sysconfig.py backup.img --image trial.img
   python3 tools/migrate_sysconfig.py backup.img --image trial.img --all-readers-v3 --apply
   fsck.fat -n trial.img
   ```

   An empty image can be initialized this way before provisioning. This
   creates only the real migration metadata, not dummy credentials, a
   guessed timezone or an empty seed.
4. To apply the same transaction to an **exclusively mounted**, checked
   offline Linux vfat card, substitute `--mount /path/to/card` for
   `--image trial.img`. Dry-run first; unmount cleanly and use
   `fsck.fat -n` after. Never use a mounted card backup that lacks the
   latest settings/seed, or assume an old fallback supports the new layout.
5. Interrupted? Keep the card offline and rerun the same command with the
   same backup. A different backup, unexpected work file, divergent
   destination, changed service unit, corrupt FAT, or failed readback stops
   the conversion rather than choosing a winner. Investigate a FAT reported
   damaged on an additional copy; do not force a repair on the handset.

The transaction reserves `/etc/pios/syscfg3` and binds its plan to the
exact input records. Files are staged, closed/synced, re-read and
published with a no-replace rename. Legacy names are retired only after the
whole destination set verifies, and the originals remain in the offline
backup. The `rin.conf` unit executing rin-service maps the exact legacy
`log=/sd/rin-service.log` line to `/var/log/rin.log`. The `timesync.conf`
unit executing timesync maps `log=/sd/timesync.log` to
`/var/log/timesync.stdio.log`, separate from the application's own
`/var/log/timesync.log` writer. No substring replacements, other unit edits,
arbitrary log overrides or .enable changes. Each replaced unit is held in the transaction directory
until the new bytes verify. With no recognized legacy entry, no unit is
modified. The default Timesync unit has no such line.

The final exact `PIOS-SYSCFG3\n` record in `/etc/pios/syscfg3/READY` is
published **last**. An unfinished or invalid marker never selects stale
secrets. After activation, repeated migration does not write anything or
revert newly advanced state. An old-only reader cannot use a promoted
card. Never recreate the flat seed or write both trees. A FAT metadata
failure is not guaranteed recoverable by software. If restoring an older
snapshot, follow the NOR entropy recovery guidance before enabling PAN;
do not boot the same stale seed on multiple devices.

Tests: `make check-sysconfig` uses synthetic data and real target FatFs on
disposable images, the ARM PAN manager, and a strict OpenSSH host-key pin.
It does not flash a kernel, read a handset key, mount physical storage, or
prove power-loss behavior of a particular SD controller.
