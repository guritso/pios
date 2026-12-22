#define CLI_VERSION "1.2.0"
#include "cli.h"
#include "graphics.h"
#include "pios/bin.h"
#include "pios/input.h"
#include "pios/keys.h"
#include "render.h"
#include "sdk/layout.h"

PIOS_PACKAGE_VERSION(CLI_VERSION);

static uint16_t pixels[FB_HEIGHT][FB_WIDTH];
static const uint8_t font[] = {
#include "font8x16.h"
};

static void pixel(int x, int y, uint16_t color)
{
    if ((unsigned)x < FB_WIDTH && (unsigned)y < FB_HEIGHT)
        pixels[y][x] = color;
}

static void line(int y, const char *text, uint16_t color)
{
    for (int x = 4; *text && x + 8 <= FB_WIDTH; x += 8, ++text) {
        const uint8_t *glyph = font + (*text - 32) * 16;
        for (int row = 0; row < 16; ++row)
            for (int bit = 0; bit < 8; ++bit)
                if (glyph[row] & (128 >> bit))
                    pixels[y + row][x + bit] = color;
    }
}

static void clear(void)
{
    for (unsigned y = 0; y < FB_HEIGHT; ++y)
        for (unsigned x = 0; x < FB_WIDTH; ++x)
            pixels[y][x] = 0;
}

/* Retain one edge even when press and release arrive between callbacks. */
struct keys {
    uint8_t down, previous, pending[8], read, count;
};

static void handle_key(struct keys *keys, const struct input_event *ev)
{
    unsigned code = ev->key;
    if (code == VITA_SOFT_RIGHT || code == '*' || code == 0x12a) {
        if (ev->type == INPUT_PRESS) sys_exit(0);
    }
    if (ev->type == INPUT_DROPPED) {
        keys->down = keys->read = keys->count = 0;
        return;
    }
    if (code == 0x132 || code == 0x133) code -= 0x100;
    if (code != '2' && code != '3') return;
    unsigned mask = 1u << (code - '2');
    if (ev->type == INPUT_RELEASE) keys->down &= ~mask;
    else if (ev->type == INPUT_PRESS && !(keys->down & mask)) {
        keys->down |= mask;
        if (keys->count < sizeof keys->pending) {
            keys->pending[(keys->read + keys->count) & 7u] = code;
            ++keys->count;
        }
    }
}

static const char *draw_key(struct keys *keys)
{
    unsigned key = 0;
    if (keys->count && keys->pending[keys->read] != keys->previous) {
        key = keys->pending[keys->read];
        keys->read = (keys->read + 1) & 7u;
        --keys->count;
    }
    keys->previous = key;
    return key == '2' ? "Tecla 50" : key == '3' ? "Tecla 51" : "";
}

static void poll_keys(int fd, struct keys *keys, struct input_poll *poll)
{
    for (unsigned n = 0; n < 32; ++n) {
        int rc = sys_ioctl(fd, INPUTIO_POLL, poll);
        if (rc < 0) { put_err(rc); sys_exit(1); }
        if (!rc) return;
        handle_key(keys, &poll->event);
    }
}

struct lcd_rate {
    uint32_t sampled_at, frames;
    int fps, sampled;
};

static void sample_lcd(struct lcd_rate *rate, uint32_t now)
{
    /* The kernel publishes a completed-scene rate once per second. Query
     * its last sample only a few times per second, and only to draw. */
    enum { SAMPLE_INTERVAL_MS = 250 };
    if (rate->fps == TORUS_DRAW_RATE ||
        (rate->sampled && now - rate->sampled_at < SAMPLE_INTERVAL_MS))
        return;
    rate->sampled = 1;
    rate->sampled_at = now;
    struct display_status status;
    int rc = svc3(SYS_DISPLAY_STATS, DISPLAY_STATS_STATUS, (uintptr_t)&status, sizeof status);
    if (rc < 0 || status.version != DISPLAY_STATUS_VERSION) {
        rate->fps = TORUS_DRAW_RATE;
        return;
    }
    if (!(status.flags & DISPLAY_GRAPHICS) || status.frames < rate->frames)
        rate->fps = TORUS_LCD_WARMUP;
    if ((status.flags & DISPLAY_GRAPHICS) && (status.fps || rate->fps >= 0))
        rate->fps = status.fps > 999 ? 999 : (int)status.fps;
    rate->frames = status.frames;
}

__attribute__((noreturn)) void _start(int argc, char **argv, char **envp)
{
    env_init(envp);
    if (argc == 2 && cli_info("torus", argv[1],
                              "torus [--draw-fps]\n2 mesh, 3 pace, right softkey exits.", 1)) sys_exit(0);
    int draw_rate = argc == 2 && str_eq(argv[1], "--draw-fps");
    if (argc != 1 && !draw_rate) { err_text("usage: torus [--draw-fps]"); sys_exit(2); }
    struct lcd_rate rate = {.fps = draw_rate ? TORUS_DRAW_RATE : TORUS_LCD_WARMUP};
    int fb = display_open("torus");
    if (fb < 0) sys_exit(1);
    int fd = sys_open("/dev/input0", O_RDONLY);
    if (fd < 0) { put_err(fd); sys_exit(1); }

    struct input_poll poll;
    struct keys keys = {0};
    if (sys_ioctl(fb, FBIO_IMMEDIATE, (void *)1)) {
        err_text("torus: current PiOS realtime display ABI required");
        sys_exit(1);
    }

    poll_keys(fd, &keys, &poll);
    uint32_t last = poll.now_ms;
    enum { LEGACY_INTERVAL_MS = 80, LEGACY_IDLE_MS = 10, SLOT_TIMEOUT_MS = 150 };
    int pace = VUI2_ANIMATE_FAST, wait_slot = 1;
    for (;;) {
        uint32_t elapsed = poll.now_ms - last;
        if (pace != VUI2_ANIMATE_FAST && elapsed < LEGACY_INTERVAL_MS) {
            unsigned remaining = LEGACY_INTERVAL_MS - elapsed;
            svc3(SYS_SLEEP_MS, remaining < LEGACY_IDLE_MS ? remaining : LEGACY_IDLE_MS, 0, 0);
            poll_keys(fd, &keys, &poll);
            continue;
        }

        int ready = FB_READY_WRITE;
        if (wait_slot) {
            ready = svc3(SYS_IOCTL, fb, FBIO_WAIT_WRITABLE, FB_WAIT_INPUT | SLOT_TIMEOUT_MS);
            if (ready == -ENOTTY_ || ready == -ENOSYS_) {
                wait_slot = 0;
                ready = FB_READY_WRITE;
            } else if (ready == -ETIMEDOUT_ || ready == -EINTR_) {
                ready = 0;
            } else if (ready < 0) {
                put_err(ready);
                sys_exit(1);
            }
        }
        /* Use current input/time after sleeping. A key can wake us without
         * granting a slot, so exiting never needs to wait for the panel. */
        poll_keys(fd, &keys, &poll);
        if (!(ready & FB_READY_WRITE)) continue;

        uint32_t now = poll.now_ms;
        sample_lcd(&rate, now);
        struct screen_v2 surface = {
            .text = {.line = line, .key = draw_key(&keys), .width = FB_WIDTH},
            .pixel = pixel, .height = FB_HEIGHT, .frame_ms = now,
        };
        clear();
        pace = draw(&surface, rate.fps);
        if (pace < 0 || sys_write(fb, pixels, sizeof pixels) != FB_BYTES) {
            err_text("torus: frame submission failed");
            sys_exit(1);
        }
        last = now;
        /* Let the board loop submit the frame and service input and PAN. */
        svc3(SYS_YIELD, 0, 0, 0);
    }
}
