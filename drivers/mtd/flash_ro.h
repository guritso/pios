#pragma once
#include <stdint.h>

enum { FLASH_RO_BYTES = 0x400000, FLASH_RO_MAX_READ = 512 };

#ifdef PIOS_NOR_V2
#include "boot/vita/layout2.h"
static inline int flash_ro_has_layout(const volatile uint32_t *map)
{
    /* nv_map also requires chip identity and the validated board profile. */
    return vita_v2_layout(map);
}
#else
/* Only aligned LE signature words. None of these addresses comes from
 * the image. Check the low header first, then both DRPS directories. */
static inline int flash_ro_has_layout(const volatile uint32_t *map)
{
    static const struct { uint32_t offset, value; } required[] = {
        {0x000000,0xe59ff01c}, /* ARM reset vector */
        {0x0003d0,0x8000}, {0x0003d8,0x3b0000}, {0x0003dc,FLASH_RO_BYTES},
        {0x0003e0,0x3a8000}, {0x0003e4,0x3afc00},
        {0x000434,0x50415254}, {0x000438,0x494d4147}, /* TRAPGAMI */
        {0x00043c,0x368eb4}, {0x000440,0x0a60d4},
        {0x0a60d4,0x53505244}, {0x0a60dc,0x2c2db8}, {0x0a60e0,2}, /* DRPS */
        {0x0a60e4,0x4e504143}, {0x305f00,0x4e504143}, /* CAPN x 2 */
        {0x368e8c,0x424c4f43}, {0x368e90,0x75736572}, /* COLB / resu */
        {0x368e94,0x10}, {0x368e98,0x25fe1c}, {0x368e9c,0x1000},
        {0x368ea0,0x424c4f43}, {0x368ea4,0x7253736f}, /* COLB / osSr */
        {0x368ea8,0x25fe2c}, {0x368eac,0x62f8c}, {0x368eb0,0x1000},
        {0x368eb4,0x53505244}, {0x368ebc,0x17ddc}, {0x368ec0,1},
        {0x380c90,0x424c4f43}, {0x380c94,0x494d4147}, /* COLB / GAMI */
        {0x380c98,0x10}, {0x380c9c,0x17dcc}, {0x380ca0,0x35318},
    };
    if (!map)
        return 0;
    for (unsigned i=0; i<sizeof required/sizeof required[0]; ++i)
        if (map[required[i].offset/4] != required[i].value)
            return 0;
    return 1;
}

#endif

/* PiOS resident stack and application buffers are in PSRAM.
 * Exclude controller memory, unassigned space and MMU tables. */
static inline int flash_ro_output_ok(const void *ptr, unsigned bytes)
{
    if (!ptr || !bytes || bytes > FLASH_RO_MAX_READ)
        return 0;
#if defined(__arm__)
    uintptr_t addr = (uintptr_t)ptr;
    return (addr >= 0x14000000u && addr <= 0x14374000u - bytes) ||
           (addr >= 0x143b0000u && addr <= 0x143c0000u - bytes);
#else
    return 1;
#endif
}

