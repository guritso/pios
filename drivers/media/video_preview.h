#pragma once
#include <stdint.h>
/* Same full-range BT.601 arithmetic as the original app. Source is two
 * immutable 240x320 YUV422 planes. All geometry and alignment verified by
 * caller; only fixed panel dimensions reach this portable inner routine. */
static inline unsigned video_clamp(int n)
{return n<0?0u:n>255?255u:(unsigned)n;}
static inline uint16_t video_rgb565(unsigned y,int u,int v)
{
    unsigned b=video_clamp((int)y+((454*u+128)>>8));
    unsigned g=video_clamp((int)y-((88*u+183*v+128)>>8));
    unsigned r=video_clamp((int)y+((359*v+128)>>8));
    return (uint16_t)((r>>3)<<11|(g>>2)<<5|(b>>3));
}
static inline void video_render_rgb565(const uint8_t *luma,const uint8_t *chroma,
                                      unsigned w,unsigned h,unsigned rotation,uint16_t *out)
{
    enum { SW=240,SH=320 };
    unsigned rw=rotation&1u?SH:SW,rh=rotation&1u?SW:SH;
    unsigned cw=rw,ch=rh;
    if(rw*h>rh*w)cw=rh*w/h; else ch=rw*h/w;
    unsigned ox=(rw-cw)/2u,oy=(rh-ch)/2u;
    /* Each output coordinate division occurs only once, not per pixel.
       For odd rotations source rows are columns; precompute offsets. */
    unsigned xs[160];
    for(unsigned x=0;x<w;x++){
        unsigned rx=ox+x*cw/w;
        switch(rotation){
        case 0:xs[x]=rx;break;
        case 1:xs[x]=(SH-1u-rx)*SW;break;
        case 2:xs[x]=SW-1u-rx;break;
        default:xs[x]=rx*SW;break;
        }
    }
    /* Quarter turns otherwise revisit hundreds of strided source lines
       per output row. Convert a cache-sized strip in sensor row order. */
    if(rotation&1u){
        enum { ROWS=8 };
        for(unsigned y=0;y<h;y+=ROWS){
            unsigned columns[ROWS],rows=h-y<ROWS?h-y:ROWS;
            for(unsigned j=0;j<rows;j++){
                unsigned ry=oy+(y+j)*ch/h;
                columns[j]=rotation==1?ry:SW-1u-ry;
            }
            for(unsigned x=0;x<w;x++){
                const uint8_t *l=luma+xs[x],*uv=chroma+xs[x];
                for(unsigned j=0;j<rows;j++){
                    unsigned i=columns[j],c=i&~1u;
                    out[j*w+x]=video_rgb565(l[i],(int)uv[c]-128,(int)uv[c+1]-128);
                }
            }
            out+=rows*w;
        }
        return;
    }
    for(unsigned y=0;y<h;y++){
        unsigned ry=oy+y*ch/h,yo=(rotation?SH-1u-ry:ry)*SW;
        for(unsigned x=0;x<w;x++){
            unsigned i=yo+xs[x],c=i&~1u;
            *out++=video_rgb565(luma[i],(int)chroma[c]-128,(int)chroma[c+1]-128);
        }
    }
}
