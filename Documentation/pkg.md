# Managing PiOS packages

The PAN build downloads a signed HTTP index. Version 1.3.0 supports
`pkg -Syu` to refresh the index and update all installed packages with a
newer published version, then prepare a newer signed kernel if listed.
See [NOR updates and rollback](vita-reset.md#online-updates-on-a-confirmed-nor-boot).
Use `pkg -Sy kernel` to refresh and request the kernel alone. Check the
running release with `bootctl status`. Kernel images never enter /bin.
The manager also supports
`pkg -Sy nano` to refresh the catalog and install or update nano. Verification
failure stops the command before the install request. To upgrade an earlier
manager, run `pkg -Sy`, then `pkg -S pkg`. Check the active version with `pkg -V`.

The new kernel delivers the effective GET URL after any pkg.conf override.
Each progress event belongs to the requesting process. Known lengths show
a bar and byte counts. Unknown lengths show bytes received. The last
transfer event is separate from verification and publication. Check the
final result. Installs display the version that was installed; upgrades
display the previous and the resulting version. Older kernels provide
only the final blocking wait.
`make app-catalog` is for the legacy bridge.

| Command | Long form | Action |
| --- | --- | --- |
| `pkg -Sy [NAME]` | | Refresh the signed index and optionally install or replace NAME. |
| `pkg -Syu` | | Refresh the signed index and upgrade installed packages, then stage the kernel. |
| `pkg -Sl` | `pkg --sync --list` | List catalog names and published versions, one per line. |
| `pkg -S hello` | `pkg --sync hello` | Download and install hello, replacing the installed copy if present. |
| `pkg -Q` | `pkg --query` | Show the active manager and installed packages with their versions. |
| `pkg -Q hello` | `pkg --query hello` | Inspect one installed package without a bridge. |
| `pkg -R hello` | `pkg --remove hello` | Remove hello locally and release its slot. |
| `pkg -V` | `pkg --version` | Print the active manager version. |
| `pkg -h` | `pkg --help` | Show operations. Use `pkg -Sh`, `pkg -Qh` or `pkg -Rh` for examples. |

The commands `pkg install NAME` and `pkg update NAME` keep their strict
create-only and replace-only behavior. `pkg list` keeps the compact
single-line catalog. `pkg query`, `pkg remove NAME` and `pkg version`
also work. Each transfer updates one package atomically. An explicit sync
such as `pkg -S hello` installs the published build even if its version is
equal or older. Bulk upgrade only replaces older installed releases;
it does not install unrelated packages, reinstall equal versions, or
roll back to an older published version.

`pkg -S pkg` activates the standalone manager. `pkg -R pkg` restores the
resident copy. Removing the resident copy or a system applet returns
`EROFS`. Other built-in utilities can be found with `ls /bin`.
Removal unpublishes the name immediately. A process or descriptor holding
the removed generation can retain it until the last reference closes.

The unsigned development catalog above is session-local and supports
four entries plus the manager, each up to 128 KiB. The signed repository
uses dynamic install records and a device-reported transfer budget.
If the installed list ends in `next=+12`, continue with `pkg -Q +12`.
See [application storage and verification](apps.md#install-and-test-on-arch).

## Declaring a package version

Add one declaration at file scope in the application source.

```c
#include "pios/bin.h"
PIOS_PACKAGE_VERSION("1.0.0");
```

The three numeric components and separators may total at most nine characters.
The macro embeds an aligned 16-byte record in the ELF. Its bytes count toward
the size limit and are covered by the package digest. The kernel reads the
record during verification without executing the program. A package without
a valid record appears as `unknown`. Catalog digest prefixes remain build
identifiers independent of the release number.

## Signed HTTP repositories

See [repository v1](repository-v1.md) for provisioning and the publisher
contract. With a configured source, use `pkg -Sy` to refresh the signed
index and `pkg -Sl [PAGE]` to browse it. With the SD-backed store mounted,
the index and installed packages return after reboot; sync again only when
you want a newer index. The development catalog operations above apply
when no source is configured.

## Persistent layout v2

The kernel builds the root namespace. The card provides /etc, /root,
/home, /boot, /mnt, /usr and /var. /usr/bin and /bin share one verified
executable namespace. Resident commands are visible there even without
a card. Installed packages have named ELF files on the card in usr/bin.
An arbitrary file copied there does not become an installed command.
The two alternating registries and signed catalog snapshots live in
var/lib/pkg. A numbered ELF may back a pending publication or an older
process until it closes its executable. FAT power loss can still damage
metadata. Keep a backup.

On a healthy card with a configured repository, startup can initialize a
missing **or empty** `var/lib/pkg`. It never imports a loose ELF or unknown
database file. A valid `V2.READY` selects v2; without it an existing
`PIOS-TMP/PKG` still selects legacy. Bootstrap does not move, clean or seed
that legacy directory. Index signatures and rollback checks are unchanged.

Fresh initialization creates the zero-byte `PIOSPKG2.BGN` intent
exclusively in the database, then writes `PIOSPKG2.NEW`, closes and
reads it back, and publishes it with a same-directory, no-replace rename
to `V2.READY`. The expected contents are exactly the eight ASCII bytes
`PIOSPKG2` (no newline). The intent stays as provenance; it has no data
cluster and is not needed to open existing v2 stores. With no final marker
and no legacy store, a boot only resumes a recorded intent if it is the
exact empty file and the only other entry is an optional regular staging
file containing an exact prefix of the marker. It appends the missing
suffix, never truncates an unexpected record, and rechecks the published file.
FAT is not journaled: finding the intent, stage **and** final marker
together may mean two names share a cluster after a torn rename. PiOS
then refuses to open the package store. Diagnose the backup offline;
never unlink one of those names on a live card.

A partial `V2.READY` from older kernels is ambiguous and deliberately blocks
the package store. Do **not** fabricate a valid marker or delete the
database. Stop card writers, keep a complete verified partition backup,
and diagnose only a disposable copy (`fsck.fat -n`, inventory both stores
and `usr/bin`). Only if the suspect marker was the sole database entry,
there is no legacy package store or package payload to recover, and the
filesystem is clean: quarantine that marker outside the database **on the
copy** and verify a fresh bootstrap there first. Otherwise restore a known
good partition or use a signed legacy migration after resolving the
conflict offline. Keep the untouched original until recovery is verified.

Use a verified partition backup, not a whole-disk image. The following
example checks a backup, migrates a disposable copy and finally applies
the same plan to the mounted offline card. Use an exclusive mount.
The copy step can run fsck.fat -a on the disposable image.

```sh
make boot-ab
migrate() {
    uv run --no-project --with pyfatfs --with 'setuptools<81' python tools/migrate_card.py "$@"
}
migrate backup.img
cp --sparse=always backup.img trial.img
migrate trial.img --apply
migrate backup.img --mount /path/to/mounted/card --apply
```

The publisher key comes from ~/.config/pios/repository.json. All signed
snapshots and active ELF digests must verify. Keep the old store for
recovery. Old kernels continue to use it and cannot see later changes.
Do not alternate package writes between the two layouts.

For an optional signed multicall package, build app-coreutils in
pios-repository, publish coreutils.elf through the normal signing workflow
and use pkg -Sy coreutils. The aliases are listed in include/pios/coreutils.def.
In the packed NOR build, head and tail require the signed coreutils package.
Removing coreutils drops these two aliases and restores the other resident
utilities. Administrative commands and sh stay embedded. Test the package with PIOS_COREUTILS_ELF pointing to
the built ELF when running tests/repository.py.

### Signing key transition at catalog 120

The current VITA build accepts new downloads signed by the active key at
serial 120 and above. Only previously stored index files through serial
119 may use the retired key, and only for the configured key pair and
floor. This permits offline restoration of older receipts after rotation.
For migration of a pre-120 legacy backup use --config with the corresponding
old public-key configuration. Retain both public configurations and back
up the current signing seed outside the checkout and the public directory.

The development publisher on the host uses ~/.local/share/pios-repository and
the user service pios-repository.service. Only public/ is served. The
service binds to the host's LAN address on port 8080 (set it for your network). The card's /etc/pkg.conf
takes precedence over the kernel default. If the host address changes,
update the service bind address and the device URL together.


### Repository configuration writes (pkg 1.4.1)

`pkg repo set http://HOST:PORT` writes **only** `/etc/pkg.conf`. Both
the resident bootstrap and standalone manager keep reading an older
`/sd/PKG.CONF` or `/sd/REPO.URL` if a current setting is absent, but do
not create another flat file if the canonical directory is missing or
unwritable. An explicit change stages and reads back a bounded URL
before the old configuration is moved. `/etc/pios/pkgcfg/writer` is a
zero-length inode used for exclusive open-file locking on FAT (not a
PID file). A `next` or `previous` there is interrupted transaction
data; the new kernel/CLI can read the previous committed URL during
recovery and the next explicit set restores it before retrying. A
pre-1.4.1 kernel does not know this recovery name; finish a pending
configuration transaction before intentionally rolling it back. Do
not edit the scratch files or delete the legacy settings manually.

See also [the storage contract and mixed-kernel rollout rules](filesystem.md).
The publication of a signed index is not permission to activate new state
formats while an incompatible rollback kernel remains selectable.
