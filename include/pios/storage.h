#pragma once
#include "vendor/fatfs/ff.h"
enum { RAM, SD, INTERNAL, STOCK, RUN };
int run_prepare_user(unsigned uid);
int sd_prepare_home(unsigned uid);
int sd_prepare_var_tmp(void);
unsigned media_open(void);
int media_read(unsigned, unsigned char *);
int media_write(unsigned, const unsigned char *);
int media_close(void);
unsigned nv_open(void);
int nv_read(unsigned, unsigned char *);
void fs_init(void);
int fat_read_record(const char *, void *, unsigned);
unsigned ramdisk_bytes(void);
const char *tmp_sd_path(void);
int tmp_mount_sd(void); /* 1 while a large directory is being scanned. */
int tmp_mount_pending(void);
int tmp_cleanup_pending(void);
const char *vfs_virtual_root(unsigned index);
int vfs_card_root_entry(const char *name);
int tmp_sd_reserved(const char *rooted);
int sd_read_fstab(char *buf, unsigned capacity);
int sd_read_audio_policy(char *buf, unsigned capacity);
int sd_write_audio_policy(const char *buf, unsigned count);
int sd_read_battery_policy(char *buf,unsigned capacity);
int sd_write_battery_policy(const char *buf,unsigned count);
int sd_read_vibrator_policy(char *buf,unsigned capacity);
int sd_write_vibrator_policy(const char *buf,unsigned count);
int sd_read_keylight_policy(char *buf, unsigned capacity);
int sd_write_keylight_policy(const char *buf, unsigned count);
int sd_read_display_policy(char *buf, unsigned capacity);
int sd_write_display_policy(const char *buf, unsigned count);
void fstab_boot(void);
int fstab_apply(int swaps);
int tmp_umount(void);
void mount_status(char *);
void disk_scan_tick(void);
int disk_report(char *, unsigned); /* 1 while the FAT32 count is pending */
int eject_sd(void);
int sd_swap_health(void);
int sd_health(const char *origin); /* Preflight FAT state before managed writes. */
int sd_create_root_home(void); /* Create a missing account home on a healthy SD. */
void copy_tick(void);
int copy_busy(void);
#define PATH_CAP 160
const char *fs_error(FRESULT);
int fs_errno(FRESULT);
const char *errno_text(int);
const char *copy_start(const char *, const char *, int);
int copy_begin(const char *, const char *, int);
void copy_status(char *);

int sd_swap_submit(FIL *, FSIZE_t, const BYTE *, BYTE *, int *);
int sd_swap_poll(int *, int);
