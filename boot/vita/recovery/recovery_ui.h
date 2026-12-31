#pragma once
#include <stdint.h>
enum rec_state { REC_WAIT, REC_READ1, REC_READ2, REC_VERIFY, REC_DONE, REC_ERROR, REC_RX, REC_AUTH, REC_ERASE, REC_WRITE, REC_CHECK, REC_PENDING, REC_STOP };
const uint16_t *recovery_progress(enum rec_state,uint32_t,uint32_t,const char *);
#define REC_SIZE (4u*1024*1024)
#define REC_BLOCK 4096u
const uint16_t *recovery_frame(enum rec_state state,uint32_t transferred,const char *detail);
int recovery_lcd_init(void);
int recovery_lcd_present(const uint16_t*);
uint32_t vita_boot_ms(void);
__attribute__((noreturn)) void recovery_wait_unplug(void);
#ifdef PIOS_USB_INSTALL
void recovery_erased(unsigned bank, unsigned bytes);
void recovery_programmed(unsigned bank, unsigned bytes);
#endif
