#pragma once
#include <stdint.h>

/* Single read-only owner. nv_open returns logical size, including holes.
 * Never expose the mapped firmware through a command or filesystem. */
const volatile uint32_t *nv_map(void);
unsigned nv_open(void);
int nv_read(unsigned lba, unsigned char *dst);
