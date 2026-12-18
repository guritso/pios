#pragma once
#include "vendor/fatfs/ff.h"
enum { RAM, SD, INTERNAL, STOCK };
unsigned media_open(void);
int media_read(unsigned, unsigned char *);
int media_write(unsigned, const unsigned char *);
int media_close(void);
unsigned nv_open(void);
int nv_read(unsigned, unsigned char *);
void fs_init(void);
unsigned ramdisk_bytes(void);
const char *tmp_sd_path(void);
int tmp_mount_sd(void);
int tmp_sd_reserved(const char *rooted);
int sd_read_fstab(char *buf, unsigned capacity);
void fstab_boot(void);
int fstab_apply(int swaps);
int tmp_umount(void);
void mount_status(char *);
void disk_scan_tick(void);
void disk_report(char *, unsigned);
int eject_sd(void);
int sd_swap_health(void);
void copy_tick(void);
int copy_busy(void);
#define PATH_CAP 160
const char *fs_error(FRESULT);
int fs_errno(FRESULT);
const char *errno_text(int);
const char *copy_start(const char *, const char *, int);
int copy_begin(const char *, const char *, int);
void copy_status(char *);
