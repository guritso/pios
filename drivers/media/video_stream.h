#pragma once
#include <stdint.h>
/* Pack two verified DCAM planes without a second frame allocation.
 * Supports any byte-aligned offset, even partial reads inside a pair. */
static inline unsigned video_pack_uyvy(const uint8_t *y,const uint8_t *uv,unsigned pixels,unsigned off,uint8_t *out,unsigned n)
{
    if(off>=2u*pixels)return 0;
    if(n>2u*pixels-off)n=2u*pixels-off;
    for(unsigned i=0;i<n;i++){
        unsigned pos=off+i;
        out[i]=(pos&1u)?y[pos>>1]:uv[pos>>1];
    }
    return n;
}
