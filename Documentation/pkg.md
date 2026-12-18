# Managing PiOS packages

Build the Arch catalog with `make app-catalog`. Run these commands in either
PiOS terminal. The short operations follow the structure of Arch's `pacman -h`.

| Command | Long form | Action |
| --- | --- | --- |
| `pkg -Sl` | `pkg --sync --list` | List Arch catalog names and digest prefixes, one per line. |
| `pkg -S hello` | `pkg --sync hello` | Download and install hello, replacing the installed copy if present. |
| `pkg -Q` | `pkg --query` | Show the active manager and installed packages with their versions. |
| `pkg -Q hello` | `pkg --query hello` | Inspect one installed package without a bridge. |
| `pkg -R hello` | `pkg --remove hello` | Remove hello locally and release its slot. |
| `pkg -V` | `pkg --version` | Print the active manager version. |
| `pkg -h` | `pkg --help` | Show operations. Use `pkg -Sh`, `pkg -Qh` or `pkg -Rh` for examples. |

The commands `pkg install NAME` and `pkg update NAME` keep their strict
create-only and replace-only behavior. `pkg list` keeps the compact
single-line catalog. `pkg query`, `pkg remove NAME` and `pkg version`
also work. Each transaction accepts one package. Sync installs the
published build even if its version is equal or older.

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
