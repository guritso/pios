#pragma once
enum { BOOT_STATUS, BOOT_ROLLBACK, BOOT_REBOOT };
enum { UPDATE_IDLE, UPDATE_CHECK, UPDATE_ERASE, UPDATE_WRITE, UPDATE_VERIFY,
       UPDATE_ROLLBACK, UPDATE_PENDING, UPDATE_RETIRED, UPDATE_FAILED };
struct boot_status {
    unsigned running, version[2], state[2], phase, percent;
};
#ifdef PIOS_NOR_BOOT
struct bin_image;
void live_init(unsigned bank);
void ab_live_tick(void);
int live_busy(void);
int live_start(struct bin_image *, const unsigned char *, const char *);
int live_control(unsigned op, struct boot_status *out);
#endif
