# Where PiOS stores files

The VFS combines the microSD with kernel namespaces and two independent RAM volumes. It looks Unix-like but does not provide a Linux root image, Unix symlinks, persistent inode owners, or a dynamic linker. The signed **kernel lives in A/B NOR**, not in `/boot`.

| Path | What it means |
| --- | --- |
| `/`, `/mnt`, `/sd` | Root lists card entries alongside virtual mounts. `/mnt` is card-backed. `/sd` is the raw card alias, hidden in root listings; SFTP is a **restricted** export, not access to the whole local namespace. |
| `/bin`, `/usr/bin` | One executable namespace for resident programs and registered [packages](pkg.md). Copying an ELF to the card's `usr/bin` does not register a command. |
| `/usr/share`, `/usr/lib`, `/lib` | Static resources and libraries on the card. `/lib` maps to `/usr/lib`; it does not supply dynamic linking. |
| `/etc`, `/boot` | Settings and the manual signed `/boot/update.ab` inbox. Normal online kernel staging uses a separate transaction. See [system configuration](system-layout.md) and [NOR updates](vita-reset.md). |
| `/root`, `/home/<uid>` | Card-backed root and numeric account directories. VFS credentials, not FAT ownership bits, determine access. |
| `/run`, `/tmp`, `/var/tmp` | Always RAM; per-mount scratch (guarded SD or RAM); persistent card scratch, respectively. See [runtime storage](runtime-storage.md). |
| `/var/lib`, `/var/cache`, `/var/log` | Persistent service state, caches and logs. `/var/lib/pkg` is protected package metadata. Services can use a sibling such as `/var/lib/my-worker`. |
| `/swap` | Alias for the existing `/sd/swap` file. Applies only when [swap is configured](fstab.md). |
| `/internal`, `/stock` | Two views of the same 154-sector factory volume: changes in `/internal` are RAM overlays; `/stock` is read-only. |
| `/dev`, `/proc` | Kernel devices and live diagnostics. Try `ls /dev`, `cat /proc/meminfo`, `dmesg --all`. |

Use `mount` to check what actually backs `/tmp`, `df` for filesystem space, and `pwd` after login when the card is unavailable. The resident shell does not need a card; lack of a card does **not** redirect persistent paths such as `/var/tmp` into RAM.

## For app authors

Use [usr/dirs.h](../usr/dirs.h) from the same SDK as the app. Initialize the environment once with `env_init(envp)`. Resolve a directory without creating it; create it only when writing:

```c
char dir[PROC_PATH], file[PROC_PATH];
int rc = pios_dir(dir, sizeof dir, PIOS_CONFIG, "clock");
if (!rc) rc = pios_mkdirs(dir);
if (!rc) rc = pios_path(file, sizeof file, dir, "prefs");
/* Check rc before opening file. */
```

`PIOS_HOME`, `PIOS_CONFIG`, `PIOS_CACHE`, `PIOS_DATA`, `PIOS_STATE` and `PIOS_RUNTIME` use account defaults and validated environment overrides. `PIOS_PICTURES` and `PIOS_DOWNLOADS` resolve personal folders. For system writers use `PIOS_SYSCONFIG`, `PIOS_SYSSTATE`, `PIOS_SYSCACHE`, `PIOS_SYSLOG` or `PIOS_SYSRUN`. None grants privileges. A leaf is one safe component, not a slash-separated path. Always distinguish persistent state from disposable work and explicit filenames supplied by the user.

## Existing cards

The package database, [system configuration](system-layout.md) and [temporary storage](temporary-sessions.md) have **separate** ownership/version markers. One subsystem's marker is never permission to migrate another. Keep the unmodified card layout while either bootable kernel or another card writer still depends on it. Preserve a verified offline FAT **partition** backup before migration; FAT is not journaled. Kernel rollback does not roll back card files.

To inspect a stock `System` directory without changing a card, run the [offline metadata reader](../tools/audit_stock_system.py) on a verified regular partition image; it reports attributes and counts, not names or contents. A directory's FAT read-only bit (`EACCES`) and actual children (`ENOTEMPTY`) are distinct. Do not force-remove an unexplained stock directory.

See [credentials and memory](credentials-memory.md). The `make check-fhs` ARM fixtures exercise account paths, scratch quotas/cleanup and stock metadata on disposable media.
