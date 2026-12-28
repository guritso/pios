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

Fresh cards with a configured repository initialize the new store.
Legacy cards use PIOS-TMP/PKG until var/lib/pkg/V2.READY is published.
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
Removing the package restores the resident commands. Administrative commands
and sh stay embedded. Test the package with PIOS_COREUTILS_ELF pointing to
the built ELF when running tests/repository.py.

### Signing key transition at catalog 120

The current VITA build accepts new downloads signed by the active key at
serial 120 and above. Only previously stored index files through serial
119 may use the retired key, and only for the configured key pair and
floor. This permits offline restoration of older receipts after rotation.
For migration of a pre-120 legacy backup use --config with the corresponding
old public-key configuration. Retain both public configurations and back
up the current signing seed outside the checkout and the public directory.

The Arch development publisher uses ~/.local/share/pios-repository and
the user service pios-repository.service. Only public/ is served. The
service binds to 192.168.18.222 on port 8080. The card's /etc/pkg.conf
takes precedence over the kernel default. If the Arch address changes,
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
