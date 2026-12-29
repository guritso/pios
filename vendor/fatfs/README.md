# FatFs in PiOS

PiOS uses **FatFs R0.16 by ChaN**. [Original source archive](https://elm-chan.org/fsw/ff/arc/ff16.zip), SHA-256 `99f7dc1f7e095356e4a9e3dbe29959090d8b948afe2bbc5441e52fdf4b85449e`. The vendored source uses LF line endings. The upstream license is in the [header of ff.c](ff.c).

The [PiOS configuration](ffconf.h) supports FAT12/16/32, long filenames, code page 850 and five logical drives: RAM, SD, internal copy-on-write, stock read-only and the runtime RAM volume (see [drive IDs](../../include/pios/storage.h)). It sets 20 file-lock entries and enables `f_utime` for `touch`. [PiOS supplies FAT timestamps](../../fs/time.c). The formatter and exFAT are disabled. See the [filesystem guide](../../Documentation/filesystem.md) for which paths map to each drive.
