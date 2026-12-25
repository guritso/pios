/* Independent small layer; included by the framebuffer compositor. */
#pragma once
#define PIOS_OVERLAY_DRIVER
#include "pios/overlay.h"

_Static_assert(sizeof(struct pios_overlay_frame) == PIOS_OVERLAY_HEADER_BYTES, "overlay ABI size");

static uint16_t overlay_pixels[PIOS_OVERLAY_MAX_PIXELS],overlay_source[PIOS_OVERLAY_MAX_PIXELS];
static struct vita_plane app_overlay;
static unsigned overlay_version,overlay_rotation,overlay_x,overlay_y,overlay_w,overlay_h;
static int overlay_owner, overlay_pending, overlay_visible;

static void overlay_request(void)
{
    overlay_pending = 1;
    fb_present_kick();
}

int overlay_get_owner(void) { return overlay_owner; }

__attribute__((noinline, used)) int overlay_open(int pid)
{
    if(overlay_owner)return -EBUSY_;
    overlay_owner=pid;
    return 0;
}
static void overlay_hide(void)
{
    overlay_w=overlay_h=0;
    app_overlay.pixels=NULL;
    overlay_request();
}

__attribute__((noinline, used)) void overlay_close(void)
{
    overlay_owner=0;
    overlay_hide();
}

static unsigned overlay_le16(const uint8_t *p)
{
    return p[0] | (unsigned)p[1] << 8;
}

/* Legacy overlay rectangles use the same fit as a legacy framebuffer.
 * Native rectangles are tied to one output rotation; an orientation change
 * hides stale geometry until its owner submits new native coordinates. */
static void overlay_render(void)
{
    if(!overlay_w || !overlay_h)return;
    if(overlay_version==PIOS_OVERLAY_NATIVE_VERSION && overlay_rotation!=rotation){
        overlay_hide();return;
    }
    unsigned dw=output_width(),dh=output_height();
    unsigned sw=overlay_version==PIOS_OVERLAY_VERSION?FB_WIDTH:dw;
    unsigned sh=overlay_version==PIOS_OVERLAY_VERSION?FB_HEIGHT:dh;
    struct display_viewport v=viewport_fit(sw,sh,dw,dh);
    unsigned x=v.x+viewport_edge(overlay_x,v.w,sw),y=v.y+viewport_edge(overlay_y,v.h,sh);
    unsigned endx=v.x+viewport_edge(overlay_x+overlay_w,v.w,sw);
    unsigned endy=v.y+viewport_edge(overlay_y+overlay_h,v.h,sh);
    if(endx<=x || endy<=y){app_overlay.pixels=NULL;overlay_request();return;}
    unsigned a=position(x,y),b=position(endx-1,endy-1);
    unsigned ax=a%WIDTH,ay=a/WIDTH,bx=b%WIDTH,by=b/WIDTH;
    unsigned left=ax<bx?ax:bx,top=ay<by?ay:by;
    unsigned pw=(ax<bx?bx-ax:ax-bx)+1,ph=(ay<by?by-ay:ay-by)+1;
    if(pw*ph>PIOS_OVERLAY_MAX_PIXELS){app_overlay.pixels=NULL;overlay_request();return;}
    for(unsigned row=y;row<endy;row++){
        if(!(row&7))board_io_checkpoint();
        unsigned sy=sh==v.h?row-y:(row-v.y)*sh/v.h-overlay_y;
        for(unsigned col=x;col<endx;col++){
            unsigned sx=sw==v.w?col-x:(col-v.x)*sw/v.w-overlay_x,at=position(col,row);
            overlay_pixels[(at/WIDTH-top)*pw+at%WIDTH-left]=overlay_source[sy*overlay_w+sx];
        }
    }
    app_overlay=(struct vita_plane){overlay_pixels,left,top,pw,ph};
    overlay_request();
}

__attribute__((noinline, used)) int overlay_write(const void *buf, unsigned len)
{
    if(!len)return 0;
    if(len<PIOS_OVERLAY_HEADER_BYTES)return -EINVAL_;
    const uint8_t *p=buf;
    unsigned version=overlay_le16(p),flags=overlay_le16(p+12);
    if((version!=PIOS_OVERLAY_VERSION && version!=PIOS_OVERLAY_NATIVE_VERSION) ||
       overlay_le16(p+2)!=PIOS_OVERLAY_RGB565 || overlay_le16(p+14) ||
       (version==PIOS_OVERLAY_VERSION && flags) ||
       (version==PIOS_OVERLAY_NATIVE_VERSION && (flags<1||flags>4)))return -EINVAL_;
    if(version==PIOS_OVERLAY_NATIVE_VERSION && flags!=1+rotation)return -EAGAIN_;
    unsigned x=overlay_le16(p+4),y=overlay_le16(p+6),w=overlay_le16(p+8),h=overlay_le16(p+10);
    if(!x&&!y&&!w&&!h&&len==PIOS_OVERLAY_HEADER_BYTES){overlay_hide();return len;}
    unsigned sw=version==PIOS_OVERLAY_VERSION?FB_WIDTH:output_width();
    unsigned sh=version==PIOS_OVERLAY_VERSION?FB_HEIGHT:output_height();
    if(!w||!h||x>=sw||y>=sh||w>sw-x||h>sh-y ||
       w*h>PIOS_OVERLAY_MAX_PIXELS || len!=PIOS_OVERLAY_HEADER_BYTES+2*w*h)return -EINVAL_;
    p+=PIOS_OVERLAY_HEADER_BYTES;
    /* Preserve canonical logical pixels, never expose unvalidated user data
     * to scanout. ARM and wire format are both little endian. */
    memcpy(overlay_source,p,2*w*h);
    overlay_version=version;overlay_rotation=rotation;
    overlay_x=x;overlay_y=y;overlay_w=w;overlay_h=h;
    overlay_render();
    return len;
}

/* Stopped owners keep their descriptor, not the visible layer. */
static int overlay_tick(int paused)
{
    int show=app_overlay.pixels && !paused;
    int changed=show!=overlay_visible || (show && overlay_pending);
    overlay_visible=show;
    overlay_pending=0;
    return changed;
}
