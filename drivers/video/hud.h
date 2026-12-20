/* Included by lcd.h. The plane is composed only at the LCD output boundary. */
#define PIOS_DISPLAY_DRIVER
#include "pios/display.h"

enum { HUD_W = 56, HUD_H = 19, HUD_REFRESH_MS = 1000 };
static struct display_hud_status hud = {.version = HUD_ABI_VERSION};
static struct vita_plane hud_plane;
static uint16_t hud_canvas[HUD_W * HUD_H];
static unsigned hud_sample_at, hud_sample_frames, hud_last_frame, hud_cpu_start;
static int hud_owner, hud_valid_frame, hud_cpu_sample, hud_redraw;

static unsigned hud_now(void)
{
    return platform == VITA_BOARD ? sys_timer_ms() : uptime_ms;
}

__attribute__((noinline, used)) void display_hud_apply(unsigned op, struct display_hud_status *out)
{
    unsigned flags = hud.flags;
    if (op == HUD_TOGGLE) hud.flags ^= HUD_ENABLED;
    if (op == HUD_ON) hud.flags |= HUD_ENABLED;
    if (op == HUD_OFF) hud.flags &= ~HUD_ENABLED;
    if ((flags ^ hud.flags) & HUD_ENABLED)
        hud_redraw = 1;
    *out = hud;
}

/* Narrow 3×5 glyphs for the HUD's fixed numeric vocabulary. */
#define G(a,b,c,d,e) (((a)<<12)|((b)<<9)|((c)<<6)|((d)<<3)|(e))
static unsigned hud_glyph(char c)
{
    static const uint16_t digits[] = {
        G(7,5,5,5,7), G(2,6,2,2,7), G(7,1,7,4,7), G(7,1,7,1,7), G(5,5,7,1,1),
        G(7,4,7,1,7), G(7,4,7,5,7), G(7,1,2,2,2), G(7,5,7,5,7), G(7,5,7,1,7),
    };
    if (c >= '0' && c <= '9') return digits[c - '0'];
    switch (c) {
    case 'A': return G(2,5,7,5,5);
    case 'C': return G(7,4,4,4,7);
    case 'F': return G(7,4,6,4,4);
    case 'K': return G(5,5,6,5,5);
    case 'M': return G(5,7,7,5,5);
    case 'P': return G(7,5,7,4,4);
    case 'R': return G(7,5,6,5,5);
    case 'S': return G(7,4,7,1,7);
    case 'U': return G(5,5,5,5,7);
    case '%': return G(5,1,2,4,5);
    case '-': return G(0,0,7,0,0);
    default: return 0;
    }
}
#undef G

static void hud_text(int x, int y, int at, const char *text, uint16_t color)
{
    for (int col = 2; *text && col + 3 < HUD_W; col += 4, ++text) {
        unsigned glyph = hud_glyph(*text);
        for (int row = 0; row < 5; ++row)
            for (int bit = 0; bit < 3; ++bit)
                if (glyph & (1u << (14 - (row * 3 + bit)))) {
                    unsigned index = position(x + col + bit, y + at + row);
                    unsigned py = index / WIDTH - hud_plane.y;
                    unsigned px = index % WIDTH - hud_plane.x;
                    hud_canvas[py * hud_plane.w + px] = color;
                }
    }
}

static void hud_render(void)
{
    int x = (rotation % 2 ? HEIGHT : WIDTH) - HUD_W - 2, y = 2;
    unsigned a = position(x, y), b = position(x + HUD_W - 1, y + HUD_H - 1);
    unsigned ax = a % WIDTH, ay = a / WIDTH, bx = b % WIDTH, by = b / WIDTH;
    hud_plane = (struct vita_plane){hud_canvas, ax < bx ? ax : bx, ay < by ? ay : by,
                                   rotation % 2 ? HUD_H : HUD_W, rotation % 2 ? HUD_W : HUD_H};
    for (unsigned i = 0; i < HUD_W * HUD_H; ++i)
        hud_canvas[i] = 0x0863;
    char row[24];
    unsigned fps = hud.fps > 999 ? 999 : hud.fps;
    if (hud.frame_ms && hud.frame_ms <= 999)
        snprintf(row, sizeof row, "%uFPS %uMS", fps, hud.frame_ms);
    else
        snprintf(row, sizeof row, "%uFPS -MS", fps);
    hud_text(x, y, 1, row, 0x77fa);
    snprintf(row, sizeof row, "RAM %uK", hud.ram_kib);
    hud_text(x, y, 7, row, 0xffff);
    if (hud.flags & HUD_CPU_VALID) {
        snprintf(row, sizeof row, "CPU %u%%", hud.cpu_percent);
        hud_text(x, y, 13, row, 0xffff);
    }
}

static int hud_tick(int owner)
{
    if (!owner && !hud_owner && !hud_redraw)
        return 0;
    unsigned now = hud_now();
    int transition = owner != hud_owner;
    if (transition) {
        unsigned enabled = hud.flags & HUD_ENABLED;
        hud = (struct display_hud_status){.version = HUD_ABI_VERSION, .flags = enabled};
        hud_owner = owner;
        hud_sample_at = now;
        hud_sample_frames = 0;
        hud_valid_frame = 0;
        hud_cpu_sample = display_hud_cpu(owner, &hud_cpu_start);
        if (owner) hud.flags |= HUD_GRAPHICS;
    }
    unsigned elapsed = now - hud_sample_at;
    int changed = transition || hud_redraw || elapsed >= HUD_REFRESH_MS;
    if (owner && changed) {
        unsigned bytes, total;
        if (ram_usage_bytes(&bytes, &total)) hud.ram_kib = bytes / 1024;
        if (elapsed >= HUD_REFRESH_MS) {
            unsigned displayed = hud.frames - hud_sample_frames;
            hud.fps = elapsed <= 60000 ? (displayed * 1000 + elapsed / 2) / elapsed : 0;
            if (!hud_valid_frame || now - hud_last_frame >= HUD_REFRESH_MS) hud.frame_ms = 0;
            unsigned cpu = 0;
            int valid = display_hud_cpu(owner, &cpu);
            hud.flags &= ~HUD_CPU_VALID;
            if (valid && hud_cpu_sample && elapsed <= 60000 && cpu - hud_cpu_start <= elapsed) {
                hud.cpu_percent = ((cpu - hud_cpu_start) * 100 + elapsed / 2) / elapsed;
                hud.flags |= HUD_CPU_VALID;
            }
            hud_cpu_sample = valid;
            hud_cpu_start = cpu;
            hud_sample_at = now;
            hud_sample_frames = hud.frames;
        }
        if (hud.flags & HUD_ENABLED)
            hud_render();
    }
    if (!(hud.flags & HUD_ENABLED) || !owner) hud_plane.pixels = NULL;
    hud_redraw = 0;
    return changed;
}

static void hud_presented(void)
{
    unsigned now = hud_now();
    if (hud_valid_frame) hud.frame_ms = now - hud_last_frame;
    hud_last_frame = now;
    hud_valid_frame = 1;
    ++hud.frames;
}
