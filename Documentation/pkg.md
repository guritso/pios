# Install and update packages

`pkg` manages signed PiOS applications. On a compatible confirmed NOR boot it can also **stage** a signed kernel in the inactive slot. They have different lifecycles: apps can run immediately; a kernel must be tried at the next boot. There is no kernel executable in `/bin`.

## On the handset

With PAN connected and a reachable [signed repository](repository-v1.md), run:

```sh
pkg -Sy
pkg -Sl
pkg -S hello
pkg -Q hello
hello
```

Replace `hello` with a name in your own catalog. If the listing ends in `next=2`, run `pkg -Sl 2`. If the installed list ends in `next=+12`, use `pkg -Q +12`.

| Command | Effect |
| --- | --- |
| `pkg -Sy [NAME]` | Refresh and verify the index; optionally install or replace NAME only if refresh succeeds. |
| `pkg -Sl [PAGE]` | List published versions from the current index. After a successful persistent sync it works offline. |
| `pkg -S NAME` | Install the indexed version even if equal to or older than the installed version. `pkg install NAME` is create-only; `pkg update NAME` requires an existing app. |
| `pkg -Q [NAME]` / `pkg -R NAME` | Query local installations or remove one; neither needs a download. |
| `pkg -Syu` | Refresh, compare numeric versions, upgrade already-installed apps, then the manager. If no update failed, stage a newer indexed kernel if eligible. This is **not** a single transaction over all apps and the kernel. |
| `pkg -Sy kernel` | Refresh and request only the signed kernel. Check `bootctl status`; pending is not running or confirmed. |
| `pkg -V` / `pkg -h` | Show active manager version / usage. The [resident version](../include/pios/pkg_version.h) in this source is 1.4.2. |

`pkg -S pkg` activates a standalone manager for later invocations. `pkg -R pkg` removes that override, restoring the resident one. Other built-ins cannot be removed. The optional signed `coreutils` supplies selected utility aliases (including `head` and `tail` on the packed NOR build); the shell and administrative commands remain resident.

**Kernel updates:** use the [NOR update and rollback guide](vita-reset.md) before rebooting. The running slot must be confirmed, the board's power check must pass, and staging needs a healthy SD-backed temporary volume. Check the final result, not just transfer progress. A dropped terminal does not cancel a kernel worker that already accepted the image. Earlier application changes survive a kernel rollback: publish apps requiring a new ABI only after the compatible kernel is confirmed. The manual SD inbox `/boot/update.ab` is a separate mechanism.

## Repository configuration

`pkg repo` reads the card setting, not the effective compiled default. It reports `no pkg.conf` if no setting is found on readable media; with no card, it can report `ENODEV`. `pkg repo set http://HOST:PORT` selects a mirror for the already-trusted signing key; it does not add a key. Use the native PAN client's **HTTP** URL, not an HTTPS URL for this command. The separate HTTPS client does not implement pkg transport.

Changes go to `/etc/pkg.conf`; legacy `/sd/PKG.CONF` and `/sd/REPO.URL` are read only as fallbacks. The manager stages and verifies the new value before replacing the old one. Leave `/etc/pios/pkgcfg/{writer,next,previous}` alone. A later explicit set can recover an interrupted transaction; complete it before booting a kernel that cannot read the recovery name.

## Storage and recovery

The virtual `/usr/bin` and `/bin` show registered names. On a healthy persistent v2 store, named executable bytes are on the card in `usr/bin`; alternating installation records and signed index snapshots live in `var/lib/pkg`. Copying a loose ELF there does not install it. The kernel authenticates the saved index, verifies an executable's full digest before first use, then checks the blocks it reads. A running app/open descriptor retains the old generation across update or removal. Keep space for both generations. Without SD-backed storage, installs are volatile.

`V2.READY` selects the v2 database. A missing/empty database can be initialized on a healthy card; without the marker an existing `PIOS-TMP/PKG` remains the legacy store. PiOS never resolves conflicting data by picking the newest FAT timestamp.

- A valid fresh transaction has an empty `PIOSPKG2.BGN` intent and optional `PIOSPKG2.NEW` staging file until it publishes the exact eight bytes `PIOSPKG2` as `V2.READY`.
- If the marker is partial, unexpected names exist, or staging and committed names conflict, **do not fabricate the marker or remove files on the live card**. Stop writers, retain a verified offline FAT partition backup and inspect a separate copy (`fsck.fat -n`). FAT is not journaled.
- To migrate a valid legacy package store, use [tools/migrate_card.py](../tools/migrate_card.py) from the kernel checkout. Verify an offline partition backup first. The config needs the public key for its signed snapshots (use `--config` when different). For example, using a **new** trial filename:

  ```sh
  umask 077
  make boot-ab
  trial_dir=$(mktemp -d)
  cp --reflink=auto --sparse=always backup.img "$trial_dir/card.img"
  uv run --no-project --with pyfatfs --with 'setuptools<81' python tools/migrate_card.py backup.img
  uv run --no-project --with pyfatfs --with 'setuptools<81' python tools/migrate_card.py "$trial_dir/card.img" --apply
  ```

  Applying to a trial image can run `fsck.fat -a` on that copy. Only after testing it, use the original verified backup as the comparison input and `--mount /path/to/exclusively-mounted-card --apply` to migrate the offline card. The legacy store is retained. Do not alternate package writes between the two layouts.

[Wire format and keys](repository-v1.md) · [Building an application](apps.md) · [System configuration has its own migration](system-layout.md)
