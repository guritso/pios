#pragma once
#include <stdint.h>

/* SC6531E stock image 3c537da7, Thumb 0xae6 -> 0xa4c(0).
 * Shared final regulator sequence. No RTC or charger configuration.
 * Both ADI callbacks return zero on success. */
static inline int vita_shutdown(int (*read16)(uint32_t,uint32_t *),
                                int (*write16)(uint32_t,uint32_t))
{
    static const uint8_t rails[] = {0x84,0x9c,0x7c,0x54,0x48,0x60,0x38,0x6c};
    uint32_t value;
    for (unsigned i=0; i<sizeof rails; ++i) {
        uint32_t reg=0x82001400u+rails[i];
        if (read16(reg,&value) || write16(reg,value|1)) return -1;
    }
    if (write16(0x82001588,0x6e7f)) return -1;
    for (unsigned i=0; i<10000; ++i) {
        if (read16(0x82001588,&value)) return -1;
        if (value & 0x8000) {
            if (read16(0x82001418,&value)) return -1;
            return write16(0x82001418,value|0x1f);
        }
    }
    return -1;
}

/* Poll at 10 ms intervals. Treat invalid ADI samples as unknown. */
static inline int vita_unplugged(unsigned *absent, uint32_t status)
{
    if (status==0xffff || (status & (1u<<2))) *absent=0;
    else ++*absent;
    return *absent>=3;
}
