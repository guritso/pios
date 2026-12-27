/* Test-only eager verifier: the original complete bank inspection followed
 * by independent hash of copied RAM. Keep this oracle separate from the
 * optimized selection policy; never link it into a firmware build. */
#include "boot/ab.h"
#include "crypto/monocypher.h"
#include <stddef.h>
#include <string.h>

static uint32_t len32(const uint8_t *p)
{
    return p[0] | p[1]<<8 | p[2]<<16 | (uint32_t)p[3]<<24;
}
static int all(const uint8_t *p,size_t n,uint8_t v)
{
    for(size_t i=0;i<n;i++)if(p[i]!=v)return 0;
    return 1;
}
static int legacy_trial(const struct ab_device *d,unsigned i)
{
    static const uint8_t zeros[AB_PAGE];
    uint32_t off=d->capacity-AB_TRAILER+AB_PAGE;
    return all(d->slot[i]+off,AB_PAGE,0xff) &&
        !d->program(i,off,zeros,AB_PAGE) &&
        all(d->slot[i]+off,AB_PAGE,0);
}
int reference_load_boot(const struct ab_device *d,uint8_t *ram,uint32_t available,
                        uint32_t *version,int *confirmed)
{
    struct ab_slot s[2]={ab_inspect(d->slot[0],d->capacity,d->key),
                        ab_inspect(d->slot[1],d->capacity,d->key)};
    *confirmed=ab_select(s[0],s[1],1);
    if(*confirmed<0)return -1;
    for(unsigned attempt=0;attempt<2;attempt++){
        int i=ab_select(s[0],s[1],attempt);
        if(i<0)return -1;
        const uint8_t *src=d->slot[i];
        uint32_t n=len32(src+12);
        if(n>available)continue;
        memcpy(ram,src+AB_HEADER,n);
        uint8_t digest[32];
        crypto_blake2b(digest,32,ram,n);
        if(crypto_verify32(digest,src+16))continue;
        if(s[i].state==PENDING && !legacy_trial(d,i))continue;
        *version=s[i].version;
        return i;
    }
    return -1;
}

/* ld --wrap counts actual cryptographic calls, not source-code approximations. */
uint32_t hashes,signatures;
uint64_t hashed_bytes;
void __real_crypto_blake2b(uint8_t *,size_t,const uint8_t *,size_t);
int __real_crypto_eddsa_check(const uint8_t *,const uint8_t *,const uint8_t *,size_t);
void __wrap_crypto_blake2b(uint8_t *o,size_t os,const uint8_t *m,size_t n)
{
    ++hashes;hashed_bytes+=n;__real_crypto_blake2b(o,os,m,n);
}
int __wrap_crypto_eddsa_check(const uint8_t *sig,const uint8_t *pub,const uint8_t *m,size_t n)
{
    ++signatures;return __real_crypto_eddsa_check(sig,pub,m,n);
}
