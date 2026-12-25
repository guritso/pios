#pragma once
#include <stdint.h>
#include <string.h>
#include "syscode.h"
#define PIOS_DISPLAY_DRIVER
#include "pios/display.h"

/* Private single display of the resident image. The handset rotates the
 * logical view, but the hardware and both transports use physical pixels. */
#include "drivers/video/display.h"
#include "drivers/video/scanout.h"
static struct scanout lcd = {.state = LCD_PIO};
static unsigned requested_mode = DISP_PIO, active_mode = DISP_PIO;
static int lcdc_failed;
static unsigned requested_rotation=1, max_fps, present_interval, last_present_ms;
static int present_valid;

int display_mode_validate(unsigned mode)
{
    if (!mode || mode>=DISP_MODES) return -EINVAL_;
    if (mode>=DISP_LCDC) {
        if (platform!=VITA_BOARD || !vita_lcdc_supported()) return -ENODEV_;
        if (lcdc_failed) return -EIO_;
    }
    return 0;
}

__attribute__((noinline, used)) int display_mode(unsigned mode)
{
    if (!mode) return requested_mode;
    int rc=display_mode_validate(mode);
    if (rc<0) return rc;
    requested_mode=mode;
    tasks[TASK_LCD].next=uptime_ms;
    return (int)mode;
}

void display_set_fps(unsigned fps)
{
    max_fps=fps;
    /* Round up, never exceeding the configured rate on a millisecond clock.
     * No panel timing guarantee is implied by this software output cap. */
    present_interval=fps ? (1000u+fps-1u)/fps : 0;
    tasks[TASK_LCD].next=uptime_ms;
}

__attribute__((noinline, used)) void display_rotation_request(unsigned degrees)
{
    requested_rotation=degrees/90;
    tasks[TASK_LCD].next=uptime_ms;
}
static uint16_t pixels[WIDTH * HEIGHT] __attribute__((aligned(32)));
static uint16_t scan_pixels[WIDTH * HEIGHT] __attribute__((aligned(32)));
static uint16_t *back = pixels, *previous_frame = scan_pixels;
/* Full writes replace back. Only a redraw without a write needs to
 * recover the base after handing it to the controller. */
static int base_on_front;
static int previous_valid;
#include "drivers/video/font.h"

enum { CELL_W = 6, CELL_H = 12, MAX_COLS = HEIGHT / CELL_W, MAX_ROWS = HEIGHT / CELL_H - 1 };
#define COLS (output_width()/CELL_W)
#define ROWS (output_height()/CELL_H-1)


__attribute__((noinline, used)) static void line_at(int x, int y, const char *text, uint16_t color)
{
    if (!*text) return;
    // Precompute RGB565 intensities for this line against the black LCD background.
    uint16_t palette[16];
    for (unsigned i=0;i<16;i++) {
        unsigned r = ((color >> 11) * i + 7) / 15;
        unsigned g = (((color >> 5) & 63) * i + 7) / 15;
        unsigned b = ((color & 31) * i + 7) / 15;
        palette[i] = (r << 11) | (g << 5) | b;
    }
    for (; *text && x + CELL_W <= (int)output_width(); x += CELL_W, ++text) {
        unsigned ch = (unsigned char)*text;
        const uint8_t *glyph = glyphs[(ch >= 32 && ch <= 126 ? ch : '?') - 32];
        for (int row=0;row<CELL_H;row++)
            for (int col=0;col<CELL_W;col+=2) {
                uint8_t pair = *glyph++;
                frame[position(x+col,y+row)] = palette[pair >> 4];
                frame[position(x+col+1,y+row)] = palette[pair & 15];
            }
    }
}

#include "drivers/video/metrics.h"
static unsigned presentation_delay(void)
{
    if (!present_interval || !present_valid) return 0;
    unsigned elapsed=display_now()-last_present_ms;
    return elapsed>=present_interval ? 0 : present_interval-elapsed;
}

/* Scheduler deadlines use uptime's epoch; physical transfer timestamps
 * use the SDK timer's epoch. Only the relative delay crosses that boundary. */
void fb_present_kick(void)
{
    if (lcd.state!=LCD_ACTIVE)
        tasks[TASK_LCD].next=uptime_ms+(fb_owner ? presentation_delay() : 0);
}

static void presentation_started(unsigned now)
{
    last_present_ms=now;
    present_valid=1;
}

__attribute__((noinline, used)) void display_info_read(struct display_info *out)
{
    *out=(struct display_info){DISPLAY_INFO_VERSION,WIDTH,HEIGHT,output_width(),output_height(),
        rotation*90,DISPLAY_FORMAT_RGB565,0,0,max_fps};
}

#include "drivers/video/overlay.h"

static uint16_t last_plane_pixels[PIOS_OVERLAY_MAX_PIXELS];
static struct vita_plane last_plane;
/* Only the opaque overlay rectangle is changed in a full LCDC frame.
 * Keep its original pixels separately for the next overlay or base copy. */
/* Mutually exclusive storage: saved base for software composition or
 * immutable, word-pitched OSD pixels until the transfer retires. */
static uint16_t underlay[PIOS_OVERLAY_MAX_PIXELS + 2 * HEIGHT] __attribute__((aligned(32)));
#include "drivers/video/damage.h"
static int front_patched;
static int inflight_owner;
static unsigned submitted_pixels, submitted_osd;
static unsigned inflight_prepare_ms;
static struct display_timing lcd_timing = {.version = DISPLAY_TIMING_VERSION};

void display_traffic_read(struct display_traffic *out)
{
    *out = (struct display_traffic){active_mode, lcd_timing.submitted,
                                    submitted_pixels, submitted_osd, lcd_timing.timeouts};
}

__attribute__((noinline, used)) void display_timing_read(struct display_timing *out)
{
    *out = lcd_timing;
}

static void rect_read(uint16_t *dst, const uint16_t *src, const struct vita_plane *p)
{
    for (unsigned y = 0; y < p->h; y++)
        memcpy(dst + y * p->w, src + (p->y + y) * WIDTH + p->x,
               p->w * sizeof *dst);
}

static void rect_write(uint16_t *dst, const uint16_t *src, const struct vita_plane *p)
{
    for (unsigned y = 0; y < p->h; y++)
        memcpy(dst + (p->y + y) * WIDTH + p->x, src + y * p->w,
               p->w * sizeof *dst);
}

static void copy_base(uint16_t *dst)
{
    memcpy(dst, base_on_front ? previous_frame : back, FRAME_BYTES);
    if (base_on_front && front_patched)
        rect_write(dst, underlay, &last_plane);
}

/* Only the timeout fallback must recover the entire front scene in back.
 * Normal overlay-only updates can resubmit the retired front in place. */
static void restore_base(void)
{
    if (base_on_front) {
        copy_base(back);
        base_on_front = 0;
    }
    front_patched = 0;
}

/* Unicorn emulates the display bus at this boundary, not the compositor. */
__attribute__((noinline, used))
static void lcd_submit(const uint16_t *next, const uint16_t *previous,
                       const struct vita_plane *plane, const struct vita_plane *old_plane)
{
    submitted_pixels += vita_update_rows(next, previous, plane, old_plane, board_io_checkpoint, active_mode == DISP_PIO_FULL);
}

static int base_span_changed(unsigned y, unsigned x, unsigned n)
{
    const uint16_t *next = frame + y * WIDTH, *prev = previous_frame + y * WIDTH;
    const struct vita_plane *p = &last_plane;
    if (front_patched && y >= p->y && y - p->y < p->h && x < p->x + p->w && x + n > p->x) {
        unsigned a = x > p->x ? x : p->x, b = x + n < p->x + p->w ? x + n : p->x + p->w;
        if (memcmp(next + x, prev + x, (a - x) * sizeof *next) ||
            memcmp(next + a, underlay + (y - p->y) * p->w + a - p->x, (b - a) * sizeof *next))
            return 1;
        n -= b - x;
        x = b;
    }
    return memcmp(next + x, prev + x, n * sizeof *next) != 0;
}

static int scene_changed(const struct vita_plane *plane)
{
    if (!previous_valid) return 1;
    if (!plane && !front_patched) return memcmp(frame, previous_frame, FRAME_BYTES) != 0;
    for (unsigned y = 0; y < HEIGHT; ++y) {
        if (!plane || y < plane->y || y - plane->y >= plane->h) {
            if (base_span_changed(y, 0, WIDTH)) return 1;
        } else if (base_span_changed(y, 0, plane->x) ||
                   base_span_changed(y, plane->x + plane->w, WIDTH - plane->x - plane->w))
            return 1;
    }
    return 0;
}

static void note_done(unsigned mode, unsigned prepare, unsigned start, unsigned wait)
{
    ++lcd_timing.completed;
    lcd_timing.mode = mode;
    lcd_timing.prepare_ms = prepare;
    lcd_timing.start_ms = start;
    lcd_timing.done_ms = wait;
}

static void lcd_retired(int owner)
{
    note_done(DISPLAY_SCANOUT_LCDC, inflight_prepare_ms, lcd.start_ms, lcd.stop_ms - lcd.started);
    if (owner && owner == inflight_owner)
        display_scene_done(owner, lcd.stop_ms);
    inflight_owner = 0;
}

static void present(int base_changed)
{
    unsigned prepare = display_now();
    const struct vita_plane *plane = overlay_visible ? &app_overlay : NULL;
    const struct vita_plane *old = last_plane.pixels ? &last_plane : NULL;
    int overlay = !!plane != !!old ||
        (plane && old && (plane->x != old->x || plane->y != old->y ||
                         plane->w != old->w || plane->h != old->h ||
                         memcmp(plane->pixels, old->pixels, plane->w * plane->h * sizeof(uint16_t))));
    int scene = base_changed && scene_changed(plane);
    if (platform == VITA_BOARD && lcd.state == LCD_IDLE && lcd.prime == LCD_PRIMED) {
        /* Only refresh can reach here and it has retired the last transfer.
         * A full draw hands back to LCDC. Overlay-only changes keep front. */
        struct damage d = {0, 0, WIDTH, HEIGHT};
        if (active_mode >= DISP_DIRTY && (scene || overlay))
            d = damage_bounds(frame, previous_valid ? previous_frame : NULL, plane, old);
        if (frame != previous_frame) {
            if (!scene && !overlay) {
                /* Hidden changes don't need a transfer. Keep the newest
                 * base pixels for eventually moving or removing the overlay. */
                if (front_patched)
                    rect_read(underlay, frame, &last_plane);
                else if (plane) {
                    /* With OSD the front base remains unmodified. */
                    back = previous_frame;
                    previous_frame = frame;
                    frame = back;
                }
                base_on_front = 1;
                return;
            }
            back = previous_frame;
            previous_frame = frame;
        } else {
            if (!overlay) return;
            if (front_patched)
                rect_write(previous_frame, underlay, &last_plane);
        }
        front_patched = 0;
        struct vita_plane osd;
        int hardware = plane && active_mode == DISP_OSD;
        if (hardware) {
            /* The RGB565 fetch unit reads complete words. Expand both
             * edges to pixel pairs and preserve the adjacent base pixel
             * instead of exposing padding in the opaque OSD layer. */
            unsigned left = plane->x & 1u;
            unsigned right = (plane->x + plane->w) & 1u;
            osd = *plane;
            osd.x -= left;
            osd.w += left + right;
            osd.pixels = underlay;
            for (unsigned y = 0; y < osd.h; ++y) {
                uint16_t *row = underlay + y * osd.w;
                const uint16_t *base = previous_frame + (osd.y + y) * WIDTH + osd.x;
                if (left) row[0] = base[0];
                memcpy(row + left, plane->pixels + y * plane->w,
                       plane->w * sizeof *row);
                if (right) row[osd.w - 1] = base[osd.w - 1];
            }
        } else if (plane) {
            rect_read(underlay, previous_frame, plane);
            rect_write(previous_frame, plane->pixels, plane);
            front_patched = 1;
        }
        frame = back;
        base_on_front = 1;
        previous_valid = 1;
        inflight_owner = scene ? display_stats_owner : 0;
        inflight_prepare_ms = display_now() - prepare;
        if (!vita_lcdc_region(d.x, d.y, d.right - d.x, d.bottom - d.y,
                              hardware ? &osd : NULL)) {
            /* Leave the last base recoverable until the scheduler observes
             * an idle bus. No DMA was started for this submission. */
            lcdc_failed = 1;
            requested_mode = DISP_PIO;
            lcd.state = LCD_PIO;
            ++lcd_timing.timeouts;
            tasks[TASK_LCD].next = uptime_ms;
            klog("lcd", "window", "timeout, switching to PIO");
            return;
        }
        ++lcd_timing.submitted;
        submitted_pixels += (d.right - d.x) * (d.bottom - d.y);
        submitted_osd += hardware;
        presentation_started(display_now());
        scanout_start(&lcd, previous_frame + d.y * WIDTH + d.x);
    } else {
        if (scene || overlay) {
            unsigned started = display_now();
            presentation_started(started);
            ++lcd_timing.submitted;
            lcd_submit(frame, previous_valid ? previous_frame : NULL, plane, old);
            unsigned finished = display_now();
            note_done(DISPLAY_SCANOUT_PIO, started - prepare, 0, finished - started);
            if (scene) display_scene_done(display_stats_owner, finished);
        }
        if (scene || (base_changed && plane && memcmp(frame, previous_frame, FRAME_BYTES))) {
            memcpy(previous_frame, frame, FRAME_BYTES);
            previous_valid = 1;
        }
    }
    if (overlay) {
        if (plane) {
            last_plane = *plane;
            memcpy(last_plane_pixels, plane->pixels, plane->w * plane->h * sizeof *last_plane_pixels);
            last_plane.pixels = last_plane_pixels;
        } else last_plane.pixels = NULL;
    }
}

static uint16_t captured_pixel(unsigned x,unsigned y)
{
    unsigned i=position(x,y);
    unsigned px=(i%WIDTH)-last_plane.x,py=(i/WIDTH)-last_plane.y;
    return !front_patched && last_plane.pixels && px<last_plane.w && py<last_plane.h
        ? last_plane.pixels[py*last_plane.w+px] : previous_frame[i];
}

__attribute__((noinline, used)) int display_capture_native(uint8_t *out,unsigned flags)
{
    if(flags>4)return -EINVAL_;
    if(flags && flags!=1+rotation)return -EAGAIN_;
    if(!previous_valid)return -EAGAIN_;
    unsigned sw=output_width(),sh=output_height();
    unsigned dw=flags?sw:FB_WIDTH,dh=flags?sh:FB_HEIGHT;
    /* Native dimensions require no interpolation or division. */
    if(sw==dw && sh==dh){
        for(unsigned y=0;y<dh;y++)for(unsigned x=0;x<dw;x++){
            uint16_t rgb=captured_pixel(x,y);
            *out++=rgb&255;*out++=rgb>>8;
        }
    }else{
        struct display_viewport v=viewport_fit(sw,sh,dw,dh);
        uint16_t columns[HEIGHT];viewport_samples(columns,sw,v.w);
        unsigned sy=0,error=0;
        memset(out,0,FB_BYTES);
        for(unsigned y=0;y<v.h;y++){
            uint8_t *row=out+((v.y+y)*dw+v.x)*2;
            for(unsigned x=0;x<v.w;x++){
                uint16_t rgb=captured_pixel(columns[x],sy);
                *row++=rgb&255;*row++=rgb>>8;
            }
            error+=sh;
            while(error>=v.h){error-=v.h;++sy;}
        }
    }
    return 0;
}

/* Public legacy fixture and kernel ABI, retained without an extra argument. */
__attribute__((noinline, used)) int display_capture(uint8_t *out)
{ return display_capture_native(out,0); }
