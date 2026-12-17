FatFs R0.16 by ChaN. [Source archive](https://elm-chan.org/fsw/ff/arc/ff16.zip).
Archive SHA-256: `99f7dc1f7e095356e4a9e3dbe29959090d8b948afe2bbc5441e52fdf4b85449e`.
The files from `source/` use LF line endings. See the header of `ff.c` for the license.
`ffconf.h` enables four FAT12/16/32 volumes, long names, code page 850,
eight file locks, and `f_utime` for `touch` (`FF_USE_CHMOD`). Timestamps come
from `fs/time.c`. The formatter is not included in the binary.
