#pragma once
#include <stdint.h>
/* File namespace capabilities and actual length, not fabricated Unix uid/ino.
 * Permission bits reflect current PiOS volume policy, not stored Unix modes.
 * FAT timestamps retain on-disk local civil representation; zero means unknown. */
struct pios_stat { uint32_t mode, size, dev; uint16_t date, time; uint64_t ino; };
struct pios_dirent { uint64_t ino; uint32_t dev; uint32_t kind; char name[256]; };
enum { PIOS_S_IFMT=0170000, PIOS_S_IFREG=0100000, PIOS_S_IFDIR=0040000,
       PIOS_S_IFCHR=0020000, PIOS_S_IFIFO=0010000 };
enum { PIOS_F_DUPFD=0, PIOS_F_GETFD, PIOS_F_SETFD, PIOS_F_GETFL,
       PIOS_F_SETFL, PIOS_F_DUPFD_CLOEXEC };
enum { PIOS_FD_CLOEXEC=1 };
enum { PIOS_F_OK=0, PIOS_X_OK=1, PIOS_W_OK=2, PIOS_R_OK=4 };
