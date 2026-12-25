#pragma once
#include <stdint.h>
#include "pios/display.h"
#include "pios/layout.h"

/* Both supported surface geometries have the same pixel count. The output
 * has a physical 128x160 storage pitch regardless of its orientation. */
#define DISPLAY_LEGACY_GEOMETRY DISPLAY_GEOMETRY(FB_WIDTH,FB_HEIGHT)
enum { FB_MAX_ROWS = HEIGHT, FB_ROW_WORDS=(FB_MAX_ROWS+31)/32 };
static inline int geometry_valid(unsigned g)
{
    return g == DISPLAY_LEGACY_GEOMETRY || g == DISPLAY_GEOMETRY(WIDTH,HEIGHT);
}
static inline unsigned geometry_for_rotation(unsigned r)
{
    return r&1u ? DISPLAY_LEGACY_GEOMETRY : DISPLAY_GEOMETRY(WIDTH,HEIGHT);
}
struct display_viewport { unsigned x,y,w,h; };
static inline struct display_viewport viewport_fit(unsigned sw,unsigned sh,unsigned dw,unsigned dh)
{
    unsigned w=dw,h=dh;
    if(dw*sh>dh*sw)w=dh*sw/sh;
    else if(dw*sh<dh*sw)h=dw*sh/sw;
    return (struct display_viewport){(dw-w)/2,(dh-h)/2,w,h};
}
/* Map a half-open source-space edge to the first destination sample
 * belonging to it under the exact floor(dst * src / extent) rule. */
static inline unsigned viewport_edge(unsigned src,unsigned extent,unsigned source)
{
    return (src*extent+source-1)/source;
}

static inline void viewport_samples(uint16_t *samples,unsigned source,unsigned extent)
{
    unsigned at=0,error=0;
    for(unsigned x=0;x<extent;x++){
        samples[x]=at;
        error+=source;
        while(error>=extent){error-=extent;++at;}
    }
}
