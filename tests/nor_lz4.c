/* Feed the exact boot decoder raw blocks and invalid boundaries. */
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <lz4.h>

int decode_block(const uint8_t *,unsigned,uint8_t *,unsigned);
static uint8_t plain[65536], encoded[LZ4_COMPRESSBOUND(65536)+4], decoded[65544];

int main(void)
{
    unsigned rng=1;
    for (unsigned n=1;n<=sizeof plain;n*=2) {
        for (unsigned pattern=0;pattern<4;pattern++) {
            for (unsigned i=0;i<n;i++) {
                rng=rng*1664525u+1013904223u;
                plain[i]=pattern==0 ? 0 : pattern==1 ? i%11 :
                         pattern==2 ? i%64 : rng>>24;
            }
            for (unsigned shift=0;shift<4;shift++) {
                int size=LZ4_compress_default((char *)plain,(char *)encoded+shift,n,LZ4_compressBound(n));
                assert(size>0);
                uint8_t *out=decoded+shift+1;
                memset(decoded,0xa5,sizeof decoded);
                assert(decode_block(encoded+shift,size,out,n));
                assert(!memcmp(out,plain,n));
                assert(!decode_block(encoded+shift,size-1,out,n));
                assert(!decode_block(encoded+shift,size,out,n-1));
                assert(!decode_block(encoded+shift,size,out,n+1));
                assert(out[-1]==0xa5 && out[n]==0xa5);
            }
        }
    }
    const uint8_t bad[][5]={{0xf0,255,255,255,255},{0,0,0,0,0},{0,1,0,0,0},{0x1f,42,1,0,255}};
    for(unsigned i=0;i<sizeof bad/sizeof bad[0];i++)
        assert(!decode_block(bad[i],5,decoded,256));
    return 0;
}
