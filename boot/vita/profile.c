/* Linked into each authenticated kernel. No runtime stock resource scan. */
#include <stdint.h>
#include "crypto/monocypher.h"
#include "boot/vita/layout2.h"
#include "profile.inc"

__attribute__((noinline,used))
int vita_profile_matches(const volatile uint32_t *flash)
{
    if (!vita_v2_layout(flash)) return 0;
    const uint8_t *base=(const uint8_t *)flash;
    crypto_blake2b_ctx ctx;
    uint8_t actual[32];
    crypto_blake2b_init(&ctx,32);
    crypto_blake2b_update(&ctx,base,V2_BASE);
    crypto_blake2b_update(&ctx,base+V2_NV,0x7c00);
    crypto_blake2b_final(&ctx,actual);
    return crypto_verify32(actual,vita_identity)==0;
}
