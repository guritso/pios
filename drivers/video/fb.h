/* Included in console.c to share its physical surface and LCD presenter. */
#define PIOS_DISPLAY_DRIVER
#include "pios/display.h"
#include "pios/proc.h"

#include "drivers/video/rotate.h"

int fb_owner;
static int pending_frame;
static int fb_has_frame;
static int immediate_frame;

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

int fb_open(int pid)
{
    if (fb_owner) return -EBUSY_;
    fb_owner = pid;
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
    fb_has_frame = 0;
    immediate_frame = 0;
    dirty = 1;
}

int fb_write(const void *buf, unsigned len)
{
    if (!len) return 0;
    if (len != FB_BYTES) return -EINVAL_;
    wm_direct_cancel();
    base_on_front = 0;
    const uint8_t *src = buf;
    if (rotation == 1) {
        rotate_rgb565(back, src, board_io_checkpoint);
    } else for (int y = 0; y < FB_HEIGHT; ++y) {
        if (!(y & 15)) board_io_checkpoint();
        for (int x = 0; x < FB_WIDTH; ++x, src += 2)
            back[position(x, y)] = src[0] | (src[1] << 8);
    }
    fb_has_frame = 1;
    pending_frame = 1;
    if (immediate_frame || (fb_owner==wm_owner && wm_focus_immediate())) fb_present_kick();
    return len;
}


/* Called only by refresh, after LCDC retirement and frame-slot pacing.
 * The source consists of kernel-owned, page-aligned backing pages,
 * never a user pointer or a DMA source. Unchanged rows stay in the
 * retained base; the overlay is restored by copy_base when necessary. */
int fb_write_pages(const uintptr_t *pages,const uint32_t *rows)
{
    if(!fb_owner || pending_frame) return -EBUSY_;
    int full=1;
    for(unsigned i=0;i<FB_HEIGHT/32;i++) if(rows[i]!=UINT32_MAX) full=0;
    if(base_on_front && !full) copy_base(back);
    base_on_front=0;
    for(unsigned y=0;y<FB_HEIGHT;){
        if(!(rows[y>>5]&(1u<<(y&31)))){++y;continue;}
        unsigned count=1;
        while(count<8 && y+count<FB_HEIGHT &&
              (rows[(y+count)>>5]&(1u<<((y+count)&31)))) ++count;
        for(unsigned x=0;x<FB_WIDTH;){
            const uint16_t *src[8];
            unsigned span=FB_WIDTH-x;
            for(unsigned j=0;j<count;j++){
                unsigned off=((y+j)*FB_WIDTH+x)*2;
                unsigned po=off%PAGE_SIZE, available=(PAGE_SIZE-po)/2;
                src[j]=(const uint16_t *)(pages[off/PAGE_SIZE]+po);
                if(available<span) span=available;
            }
            for(unsigned i=0;i<span;i++){
                uint16_t *dst=back+position(x+i,y);
                if(rotation==1)
                    for(unsigned j=0;j<count;j++) dst[-(int)j]=src[j][i];
                else if(rotation==3)
                    for(unsigned j=0;j<count;j++) dst[j]=src[j][i];
                else
                    for(unsigned j=0;j<count;j++) back[position(x+i,y+j)]=src[j][i];
            }
            x+=span;
        }
        y+=count;
        board_io_checkpoint();
    }
    fb_has_frame=pending_frame=1;
    return 0;
}
