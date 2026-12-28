# PiOS filesystem and account contract (12.1.0)

The VFS is not an image of a Linux distribution. It exposes the stores that
actually exist on this board; FAT does not implement Unix symlinks, inode
owners or xattrs. The signed kernel is in A/B NOR, **not** in /boot. The card
is the normal persistent filesystem, and removing it is not a request to
write persistent user data into a RAM substitute.

| Interface | Actual consumer / backing |
|---|---|
| /bin, /usr/bin | Same executable namespace: built-ins + registered signed packages. Dropping a random ELF in /sd/usr/bin does not register it. |
| /usr/share | Read-only-to-users package/static data, e.g. Desktop launcher declarations and optional TinyStories model/tokenizer; files are not automatically trusted executable code. |
| /usr/lib, /lib | Same existing SD directory; there is no ELF dynamic linker in this release. |
| /boot | Manual signed SD recovery inbox **/boot/update.ab**; online pkg upgrades use their own authenticated transaction. |
| /etc | Global settings: fstab, pkg.conf, pios device policies, SSH, Bluetooth, TLS and service definitions; see [safe layout promotion](system-layout.md). |
| /root, /home/<uid> | The root account and numeric non-root accounts. FAT ownership is enforced at the VFS boundary, including raw-card aliases; no passwd/NSS database is invented. |
| /run, /run/user/<uid> | Sparse RAM filesystem independent of SD; small locks and rendezvous only. Recreated from scratch at boot. |
| /tmp | Guarded per-session SD scratch; sparse RAM on absent or unfit card. No automatic handoff that would hide live data. |
| /var/tmp | Persistent scratch, created when a real caller requests it. Never a RAM alias. |
| /var/lib, /var/cache, /var/log | Service state, cache and bounded logs. /var/lib/pkg remains owned by the package manager, not a generic writable application store. |
| /swap | Same physical file as /sd/swap. The existing fstab is valid; no resize/new allocation merely to introduce the new name. |
| /mnt, /sd | Administrative mounts; /sd remains direct access for authorized operations and existing compatibility interfaces. |
| /dev, /proc | Existing kernel namespaces. Read diagnostics with dmesg and /proc. No empty /sys directory or pretend sysfs ABI was added. |

## SDK: resolve, then create on first use

Use `#include "dirs.h"` from the same PiOS SDK as the ELF runtime.
Call `env_init(envp)` at a freestanding entry point that reads the
environment. Paths, components, return values and bounds are explicit:

```c
char dir[PROC_PATH], file[PROC_PATH];
int rc=pios_dir(dir,sizeof dir,PIOS_CONFIG,"clock");
if (!rc) rc=pios_mkdirs(dir);                        /* only on a write */
if (!rc) rc=pios_path(file,sizeof file,dir,"prefs");
if (rc<0) { /* report the errno and preserve existing state */ }
```

`PIOS_HOME`, `PIOS_CONFIG`, `PIOS_CACHE`, `PIOS_DATA`, `PIOS_STATE`
and `PIOS_RUNTIME` describe the account. Invalid/relative environment values
do not redirect writes. A numeric UID cannot inherit root's directories by
calling setuid on a process with root's old environment. `PIOS_PICTURES` and
`PIOS_DOWNLOADS` name real user folders when present. Documents/Music/Videos
are not created merely to populate a menu. The helper accepts one safe
component, not an arbitrary relative path with slash or traversal.

For system writers, use `PIOS_SYSCONFIG` (/etc), `PIOS_SYSSTATE` (/var/lib),
`PIOS_SYSCACHE` (/var/cache), `PIOS_SYSLOG` (/var/log), `PIOS_SYSRUN` (/run)
or `PIOS_TMP`. These scopes **do not grant privileges**. The root supervisor
gives each unit its own `PIOS_SERVICE` name and clean boot environment, not
the controlling SSH terminal. Fail explicitly when persistence is unavailable.

Login shells and normal personal launches receive PATH=/usr/bin:/bin, HOME,
USER, LOGNAME, XDG_CONFIG_HOME, XDG_CACHE_HOME, XDG_DATA_HOME, XDG_STATE_HOME
and XDG_RUNTIME_DIR. Desktop and the shell pass exported overrides to children.
Legacy spawn without envp supplies account defaults; a program passing its
own explicit empty envp to execve keeps it empty. Ordinary interpretation of
an explicit user file or document path (e.g. Nano) is unchanged.

## Existing cards, apps and rollback

Use [temporary ownership / GC](temporary-sessions.md), [runtime volumes and
permissions](runtime-storage.md), [pkg layout v2](pkg.md) and
[system record migration](system-layout.md). These are separate versioned
stores: one READY marker does not authorize changes in another.

* Keep **legacy system configuration authoritative** while either selectable
  NOR kernel could still use it; never duplicate an advancing boot RNG seed.
  SSH server identity, authorized keys, password verifier and PAN pairings are
  not generated anew. Do not run offline migration on a card also mounted by
  the handset.
* New Clima, Timesync and Screenshot each expose `--migrate`; run on the
  intended account with adequate free space. Valid existing generations win,
  conflicting files do not get overwritten, old originals are preserved.
  New captures are in HOME/Pictures/Screenshots. The restricted SFTP export
  is **not** a general bridge into HOME: use the authenticated screenshot
  exporter. Nano's editing scratch is transient; saving still edits only the
  chosen document. Files defaults to HOME with an accessible fallback and
  toggles dotfiles; Desktop continues to use existing config suffixes.
* New Rin and rin-service are a pair. Use the **companion repository's**
  `integrations/rin/README.md` for release gates, local provisioning, offline
  backup, forward/resume and reversal. Keep the currently working service
  when a fallback slot is not eligible; never reset counters or publish a key
  in an ELF/archive. Leave normal application upgrades off the 12.0 transition
  catalog until their rollback requirements hold.
* Static resources do not warrant replacing the signed ELF container here:
  shared launcher files can be administrator-provisioned, and optional user
  models are data. No unsigned post-install scripts, executable extraction,
  arbitrary SD aliases or new host dependency are required at runtime.

## Coverage of the reference 29-entry catalog

This audit used the signed catalog at serial 128. A new path in an SDK is
not evidence that an installed older ELF stopped writing the old path.

| Producer(s) | Result |
|---|---|
| `clima` 0.5.0 | Personal settings and A/B city records under XDG config, caches under XDG cache; highest valid generation selected, originals retained. |
| `timesync` 0.4.0 | Global settings under /etc, own bounded diagnostic log under /var/log. A legacy supervisor capture uses a **different** .stdio.log, so two tasks do not open one FAT writer. |
| `screenshot` 1.3.0, `files` 2.3.0, `desktop` 3.4.0 | Personal capture path, HOME navigation, XDG appearance; device/filesystem discovery and launcher resources remain independent of host tools. |
| `monitor` 2.1.1, `system` 3.3.1, `terminal` 1.5.2, `nano` 1.4.0 | Shared account-aware GUI preferences; editor scratch is per-boot and does not leave paging files in the card root. An explicitly named document is not a migration target. |
| `pkg` 1.4.1 | The resident and standalone versions report the same name/version through the registry; the signed override remains independently replaceable. Configuration has the canonical path and persistent manifests retain ownership and integrity. |
| `rin` 0.15.0, `rin-service` 0.3.0 | New generic pair; private state and the independently verified existing identity require the separate protected migration. Never publish a device-specific ELF as a substitute. |
| `tinystories` 1.1.0 | Exact optional model/tokenizer pair can be shared in /usr/share or live under XDG data. No forced download, host inference, bundled model or requirement that all users install it. |
| `breakout`, `hud`, `morse`, `overlay-demo`, `sky`, `slalom`, `torus` | Device/GUI clients. Bundled game assets are internal to their package. No automatic persistent card-root store requiring a new package. |
| `bench`, `coreutils`, `dash`, `hello`, `keytap`, `linkdata`, `pifetch`, `speedtest` | Diagnostics, shell, explicit operands, streams, /proc and/or self-contained link-test payload. Explicit operator-selected input/output is not silently redirected. |
| `kernel` 12.1.0 | Signed NOR update. The card root is **not** the package installation location for the kernel. |

No new versions are advertised merely to replace an unchanged executable.
Read-only raw-card administration and explicit command operands remain
supported. For audio, distinguish transient /dev input/output and an explicit
recording destination from application-owned settings or caches. Never check
a recording into either source repository.

**Rollout order:** publish only the newer kernel on a catalog usable by older
installations, confirm the successful A/B trial on hardware, then enable
compatible application packages. The companion publisher's
`publish --expect-serial N --only kernel` aborts if any other staged record
changed. Keep the previous pool objects for clients holding the old signed
index. As long as an old fallback can boot, do not migrate the shared Rin
identity or switch the irreversible system layout. A private QA catalog or an
emulator passing does not constitute a production publication.

## Stock System directory

An empty listing and an old `rmdir: ENOTEMPTY` are not evidence of FAT
corruption. Before 12.1, the VFS translated *every* FatFs FR_DENIED on a
directory to ENOTEMPTY, including the FAT read-only bit. The implementation
now reports EACCES for that bit and ENOTEMPTY for a directory with children.
Do not force-delete, clear attributes, or repair an unexplained stock directory.
To inspect (not modify) an **offline regular FAT partition image**:

```sh
uv run --no-project --with pyfatfs --with 'setuptools<81' \
    python tools/audit_stock_system.py /path/to/verified-card-partition.img
```

It returns only attributes and counts, not filenames or file contents. It
refuses block devices. On the live 12.0 reference handset the all-entries
listing returned empty; the underlying flag still needs an actual offline
metadata read before claiming this particular directory's cause.

## Validation

Run `make check-fhs check-storage check-services check-sysconfig` in addition
to the documented ARM process, memory-pressure, A/B, battery and PAN suites.
`check-fhs` executes real ARM entry points against disposable FAT images for
ownership, full-media conditions, quota accounting, crash recovery, SD claims
and stock metadata; it never edits a real SD card. `make check-nor-builtins`
on the approved board build checks the **existing** signed slot bound and
executes the exact embedded ELF bytes, including shell profiles.

Separately record real handset slot, update phase, battery/external power,
service health and post-boot confirmation. A signed file, CLI output saying
“pending”, and a successfully booted confirmed slot are **three distinct
milestones**.
