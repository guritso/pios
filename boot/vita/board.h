#pragma once
#include <stdint.h>
#include "boot/ab.h"

#define NOR_MAP 0x10000000u
#ifdef PIOS_NOR_V2
#include "layout2.h"
#define SLOT_BASE V2_BASE
#define SLOT_SIZE V2_BANK
#else
#define SLOT_BASE 0x100000u
#define SLOT_SIZE 0x100000u
#endif
#define KERNEL_BASE 0x14000000u
#define REG32(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define BOOT_MAGIC 0x56414230u
#define SLOT_ADDR(i) (NOR_MAP + SLOT_BASE + SLOT_SIZE*(i))
int nor_probe(void);
int nor_program(unsigned bank,uint32_t off,const uint8_t *data,uint32_t size);
int nor_erase(unsigned bank);
int boot_watchdog(int enable);
void sd_update_boot(void);
int boot_health_ok(void);
