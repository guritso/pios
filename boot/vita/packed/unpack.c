#include <stdint.h>

/* Independent raw LZ4 blocks. No dictionary or history across boundaries.
 * Input and output sizes are capped by the linker and the RAM layout. */
#ifdef PIOS_NOR_V2
#define RAW_LIMIT 0x1c0000u
#define INPUT_LIMIT 0x1c0000u
#else
#define RAW_LIMIT 0x180000u
#define INPUT_LIMIT 0x100000u
#endif
typedef uint8_t byte;
static unsigned length(const byte **p,const byte *end,unsigned n)
{
    if (n==15) {
        unsigned v;
        do {
            if (*p==end) return UINT32_MAX;
            v=*(*p)++;
            n+=v;
        } while (v==255);
    }
    return n;
}

static void copy(byte *dst,const byte *src,unsigned n)
{
    /* ARM926 unaligned word accesses rotate. Only use aligned pairs.
     * A match may consume bytes produced earlier in this same copy. */
    typedef uint32_t word __attribute__((may_alias));
    if (!(((uintptr_t)src^(uintptr_t)dst)&3)) {
        while (n && ((uintptr_t)dst&3)) { *dst++=*src++; n--; }
        while (n>=4) {
            *(word *)dst=*(const word *)src;
            dst+=4; src+=4; n-=4;
        }
    }
    while (n--) *dst++=*src++;
}

int decode_block(const byte *p,unsigned size,byte *start,unsigned capacity)
{
    if (!size || size>INPUT_LIMIT || !capacity || capacity>RAW_LIMIT) return 0;
    const byte *end=p+size;
    byte *out=start,*limit=start+capacity;
    while (p<end) {
        unsigned token=*p++;
        unsigned n=length(&p,end,token>>4);
        if (n>(unsigned)(end-p) || n>(unsigned)(limit-out)) return 0;
        copy(out,p,n);
        out+=n; p+=n;
        if (p==end) return out==limit;
        if (end-p<2) return 0;
        unsigned distance=p[0]+256u*p[1];
        p+=2;
        if (!distance || distance>(unsigned)(out-start)) return 0;
        n=length(&p,end,token&15);
        if (limit-out<4 || n>(unsigned)(limit-out)-4) return 0;
        copy(out,out-distance,n+4);
        out+=n+4;
    }
    return 0;
}

#ifndef HOST_TEST
extern const byte __blocks[],__blocks_end[];
static unsigned le32(const byte *p)
{
    return p[0]|p[1]<<8|p[2]<<16|(unsigned)p[3]<<24;
}
int unpack(void)
{
    const byte *p=__blocks;
    unsigned offset=0;
    while (p<__blocks_end) {
        if (__blocks_end-p<8) return 0;
        unsigned size=le32(p),raw=le32(p+4);
        p+=8;
        if (size>(unsigned)(__blocks_end-p) || raw>RAW_LIMIT-offset) return 0;
        if (!decode_block(p,size,(byte *)(0x14000000u+offset),raw)) return 0;
        offset+=raw;
        p+=size;
    }
    return offset!=0;
}
#endif
