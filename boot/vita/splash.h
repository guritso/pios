#pragma once
#include <stdint.h>
/* Never block secure boot on an absent/wrong panel or a stuck peripheral. */
uint32_t vita_boot_ms(void);
int vita_early_splash(void);
/* Reuse the existing handoff stack reservation; old kernels ignore this area. */
#define VITA_TIMING_ADDR 0x143b0030u
#define VITA_TIMING_MAGIC 0x5654494du
struct vita_boot_timing {
    uint32_t magic,version,stage,splash,probe,inspect,copy_begin,copy_done,verify,handoff;
    int32_t splash_status;
    uint32_t copies,slot,release,auth_ms,copy_ms,hash_ms;
};
#define VITA_TIMING ((volatile struct vita_boot_timing *)(uintptr_t)VITA_TIMING_ADDR)

enum { VITA_NO_BANK, VITA_WATCHDOG, VITA_ROLLBACK };
__attribute__((noreturn,cold)) void vita_boot_failure(unsigned reason);
