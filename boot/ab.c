#include "ab.h"
#include "crypto/monocypher.h"

static uint32_t le32(const uint8_t *p)
{
    return p[0] | p[1]<<8 | p[2]<<16 | (uint32_t)p[3]<<24;
}

static int filled(const uint8_t *p, unsigned count, uint8_t value)
{
    while (count--) if (*p++ != value) return 0;
    return 1;
}

/* VITA4AB1 | release | payload bytes | BLAKE2b-256 | EdDSA-BLAKE2b */
int ab_header_ok(const uint8_t *image, uint32_t size, const uint8_t key[32])
{
    const char magic[] = "VITA4AB1";

    if (!image || !key || size <= AB_HEADER || filled(key,32,0)) return 0;
    for (unsigned i=0; i<8; i++) if (image[i]!=magic[i]) return 0;
    if (!le32(image+8) || le32(image+12)!=size-AB_HEADER) return 0;
    return !crypto_eddsa_check(image+48,key,image,48);
}

int ab_verify(const uint8_t *image, uint32_t size, const uint8_t key[32])
{
    uint8_t digest[32];
    if (!ab_header_ok(image,size,key)) return 0;
    crypto_blake2b(digest,32,image+AB_HEADER,size-AB_HEADER);
    return crypto_verify32(digest,image+16)==0;
}

struct ab_slot ab_inspect(const uint8_t *base, uint32_t capacity, const uint8_t key[32])
{
    struct ab_slot bad = {0, INVALID};
    if (!base || capacity<=AB_HEADER+AB_TRAILER || capacity%AB_PAGE) return bad;
    const uint8_t *commit = base+capacity-AB_TRAILER;
    const uint8_t *trial = commit+AB_PAGE, *confirm = trial+AB_PAGE;
    uint32_t len = le32(base+12);
    if (!filled(commit,AB_PAGE,0) || len>capacity-AB_TRAILER-AB_HEADER ||
        !ab_verify(base,len+AB_HEADER,key)) return bad;
    /* A torn trial consumes the attempt. A torn confirmation never promotes. */
    unsigned state = TRIED;
    if (filled(trial,AB_PAGE,0xff) && filled(confirm,AB_PAGE,0xff)) state=PENDING;
    if (filled(trial,AB_PAGE,0) && filled(confirm,AB_PAGE,0)) state=GOOD;
    return (struct ab_slot){le32(base+8),state};
}

int ab_select(struct ab_slot a, struct ab_slot b, int confirmed_only)
{
    int good = a.state==GOOD ? 0 : -1;
    if (b.state==GOOD && (good<0 || b.version>a.version)) good=1;
    if (good<0 || confirmed_only) return good;
    struct ab_slot other = good ? a : b;
    if (other.state==PENDING && other.version>(good ? b : a).version) return 1-good;
    return good;
}

/* Pointer ABI for the host loader and the ARM test harness. */
int ab_choose(const uint8_t *a, const uint8_t *b, uint32_t size,
              const uint8_t *key, int confirmed_only)
{
    return ab_select(ab_inspect(a,size,key),ab_inspect(b,size,key),confirmed_only);
}
