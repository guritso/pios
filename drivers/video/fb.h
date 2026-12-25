/* Included in console.c to share its physical surface and LCD presenter. */
#define PIOS_DISPLAY_DRIVER
#include "pios/display.h"
#include "pios/proc.h"
#include "drivers/video/rotate.h"

int fb_owner;
static int pending_frame, fb_has_frame, immediate_frame;
static unsigned keep_awake;

int fb_keep_awake_set(unsigned enabled)
{
    if(enabled>1)return -EINVAL_;
    keep_awake=enabled;
    return 0;
}
unsigned fb_keep_awake_get(void){return keep_awake;}
static unsigned fb_geometry=DISPLAY_LEGACY_GEOMETRY;
/* Cache only when the physical FD source would otherwise be lost: a
 * mismatched write, output rotation, VT pause, or entry to a direct WM
 * surface. A matching full-frame write needs only the original fast
 * transform, with no redundant 40 KiB copy in the hot path. */
static uint16_t fb_source[FB_BYTES/2] __attribute__((aligned(32)));
static unsigned fb_source_geometry;
static int fb_source_cached;

__attribute__((noinline, used)) unsigned fb_get_geometry(void) { return fb_geometry; }
__attribute__((noinline, used)) int fb_set_geometry(unsigned g)
{
    if(!geometry_valid(g))return -EINVAL_;
    fb_geometry=g;
    /* Geometry describes future writes, not an already submitted frame.
     * In particular changing the compositor FD cannot revoke a client's
     * independent direct presentation lease. */
    return 0;
}

int fb_writable(void) { return !pending_frame; }

static void fb_consume_pending(void)
{
    if (!pending_frame) return;
    pending_frame = 0;
    proc_fb_wake(fb_owner);
}

void fb_set_immediate(int enabled)
{
    immediate_frame = enabled;
    if (enabled && pending_frame) fb_present_kick();
}

__attribute__((noinline, used)) int fb_open(int pid)
{
    if (fb_owner) return -EBUSY_;
    fb_owner = pid;
    keep_awake=0;
    fb_geometry=DISPLAY_LEGACY_GEOMETRY;
    fb_source_geometry=0;
    fb_source_cached=0;
    fb_has_frame = 0;
    immediate_frame = 1;
    base_on_front = 0;
    memset(back, 0, FRAME_BYTES);
    pending_frame = 1;
    return 0;
}

void fb_close(void)
{
    fb_owner = 0;
    keep_awake=0;
    fb_source_geometry=0;
    fb_source_cached=0;
    fb_has_frame = 0;
    immediate_frame = 0;
    dirty = 1;
}

static uint16_t base_pixel(unsigned i)
{
    if(!base_on_front)return back[i];
    unsigned x=i%WIDTH-last_plane.x,y=i/WIDTH-last_plane.y;
    if(front_patched && x<last_plane.w && y<last_plane.h)
        return underlay[y*last_plane.w+x];
    return previous_frame[i];
}

/* Called only after scanout retirement, before its retained base is
 * overwritten. A native previous frame can be inverted exactly without
 * multiplying work on every write. Direct surfaces retain their own pages. */
static void fb_cache_source(void)
{
    if(!fb_source_geometry || fb_source_cached)return;
    unsigned sw=DISPLAY_GEOMETRY_WIDTH(fb_source_geometry),sh=DISPLAY_GEOMETRY_HEIGHT(fb_source_geometry);
    if(sw!=output_width() || sh!=output_height())return;
    if(rotation==0 && (!base_on_front || !front_patched))
        memcpy(fb_source,base_on_front?previous_frame:back,FB_BYTES);
    else for(unsigned y=0;y<sh;y++){
        if(!(y&7))board_io_checkpoint();
        for(unsigned x=0;x<sw;x++)fb_source[y*sw+x]=base_pixel(position(x,y));
    }
    fb_source_cached=1;
}

static void fb_render_pixels(const uint8_t *raw)
{
    base_on_front=0;
    unsigned sw=DISPLAY_GEOMETRY_WIDTH(fb_source_geometry),sh=DISPLAY_GEOMETRY_HEIGHT(fb_source_geometry);
    unsigned dw=output_width(),dh=output_height();
    if(!sw || !sh){memset(back,0,FRAME_BYTES);return;}
    if(sw==dw && sh==dh){
        if(rotation==1){
            rotate_rgb565(back,raw,board_io_checkpoint);
        } else if(rotation==0){
            memcpy(back,raw,FRAME_BYTES);
        } else if(rotation==2){
            for(unsigned y=0;y<sh;y++){
                for(unsigned x=0;x<sw;x++,raw+=2)back[FB_BYTES/2-1-y*sw-x]=raw[0]|(uint16_t)raw[1]<<8;
                if(!(y&7))board_io_checkpoint();
            }
        } else for(unsigned y=0;y<sh;y++){
            if(!(y&15))board_io_checkpoint();
            for(unsigned x=0;x<sw;x++,raw+=2)back[position(x,y)]=raw[0]|(uint16_t)raw[1]<<8;
        }
        return;
    }
    struct display_viewport v=viewport_fit(sw,sh,dw,dh);
    uint16_t columns[HEIGHT];
    viewport_samples(columns,sw,v.w);
    memset(back,0,FRAME_BYTES);
    unsigned sy=0,error=0;
    for(unsigned y=0;y<v.h;y++){
        if(!(y&7))board_io_checkpoint();
        const uint8_t *row=raw+sy*sw*2;
        for(unsigned x=0;x<v.w;x++){
            const uint8_t *p=row+2*columns[x];
            back[position(v.x+x,v.y+y)]=p[0]|(uint16_t)p[1]<<8;
        }
        error+=sh;
        while(error>=v.h){error-=v.h;++sy;}
    }
}

static void fb_render_source(void)
{
    if(!fb_source_cached){base_on_front=0;memset(back,0,FRAME_BYTES);return;}
    fb_render_pixels((const uint8_t *)fb_source);
}

__attribute__((noinline, used)) int fb_write(const void *buf, unsigned len)
{
    if (!len) return 0;
    if (len != FB_BYTES) return -EINVAL_;
    wm_direct_cancel();
    fb_source_geometry=fb_geometry;
    fb_source_cached=fb_geometry!=geometry_for_rotation(rotation);
    if(fb_source_cached)memcpy(fb_source,buf,FB_BYTES);
    fb_render_pixels(fb_source_cached?(const uint8_t *)fb_source:buf);
    fb_has_frame = 1;
    pending_frame = 1;
    if (immediate_frame || (fb_owner==wm_owner && wm_focus_immediate())) fb_present_kick();
    return len;
}

static inline int row_dirty(const uint32_t *rows,unsigned y)
{ return !!(rows[y>>5]&(1u<<(y&31))); }

/* Called only by refresh, after LCDC retirement and frame-slot pacing.
 * Page-backed sources are kernel-owned, never user pointers or DMA sources.
 * Native orientations retain the exact dirty row fast path. Only a legacy
 * or deliberately different geometry is fitted; the source stays intact. */
__attribute__((noinline, used)) int fb_write_pages(const uintptr_t *pages,const uint32_t *rows,unsigned geometry)
{
    if(!fb_owner || pending_frame) return -EBUSY_;
    if(!geometry_valid(geometry))return -EINVAL_;
    fb_cache_source();
    unsigned sw=DISPLAY_GEOMETRY_WIDTH(geometry),sh=DISPLAY_GEOMETRY_HEIGHT(geometry);
    unsigned dw=output_width(),dh=output_height();
    int full=1;
    for(unsigned i=0;i<sh/32;i++) if(rows[i]!=UINT32_MAX) full=0;
    if(sw!=dw || sh!=dh){
        struct display_viewport v=viewport_fit(sw,sh,dw,dh);
        uint16_t columns[HEIGHT];
        viewport_samples(columns,sw,v.w);
        if(full)memset(back,0,FRAME_BYTES);
        else if(base_on_front)copy_base(back);
        base_on_front=0;
        unsigned sy=0,error=0;
        for(unsigned y=0;y<v.h;y++){
            if(row_dirty(rows,sy)){
                unsigned row=sy*sw*2;
                for(unsigned x=0;x<v.w;x++){
                    unsigned off=row+2*columns[x];
                    const uint16_t *p=(const uint16_t *)(pages[off/PAGE_SIZE]+off%PAGE_SIZE);
                    back[position(v.x+x,v.y+y)]=*p;
                }
            }
            if(!(y&7))board_io_checkpoint();
            error+=sh;
            while(error>=v.h){error-=v.h;++sy;}
        }
    } else {
        if(base_on_front && !full)copy_base(back);
        base_on_front=0;
        if(!(rotation&1u)){
            /* Portrait has contiguous physical rows. Only 180 degrees
             * requires reversing the order within each row. */
            for(unsigned y=0;y<sh;y++){
                if(!row_dirty(rows,y))continue;
                unsigned off=y*sw*2,left=sw*2,x=0;
                while(left){
                    unsigned po=off%PAGE_SIZE,n=PAGE_SIZE-po;
                    if(n>left)n=left;
                    const uint16_t *src=(const uint16_t *)(pages[off/PAGE_SIZE]+po);
                    uint16_t *dst=back+position(x,y);
                    if(rotation==0)memcpy(dst,src,n);
                    else for(unsigned i=0;i<n/2;i++)dst[-(int)i]=src[i];
                    x+=n/2;off+=n;left-=n;
                }
                if(!(y&7))board_io_checkpoint();
            }
        } else for(unsigned y=0;y<sh;){
            if(!row_dirty(rows,y)){++y;continue;}
            unsigned count=1;
            while(count<8 && y+count<sh && row_dirty(rows,y+count))++count;
            for(unsigned x=0;x<sw;){
                const uint16_t *src[8];
                unsigned span=sw-x;
                for(unsigned j=0;j<count;j++){
                    unsigned off=((y+j)*sw+x)*2;
                    unsigned po=off%PAGE_SIZE,available=(PAGE_SIZE-po)/2;
                    src[j]=(const uint16_t *)(pages[off/PAGE_SIZE]+po);
                    if(available<span)span=available;
                }
                for(unsigned i=0;i<span;i++){
                    uint16_t *dst=back+position(x+i,y);
                    if(rotation==1)
                        for(unsigned j=0;j<count;j++)dst[-(int)j]=src[j][i];
                    else
                        for(unsigned j=0;j<count;j++)dst[j]=src[j][i];
                }
                x+=span;
            }
            y+=count;
            board_io_checkpoint();
        }
    }
    fb_has_frame=pending_frame=1;
    return 0;
}
