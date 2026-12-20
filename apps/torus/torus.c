#define CLI_VERSION "1.0.0"
#include "cli.h"
#include "graphics.h"
#include "pios/bin.h"
#include "pios/input.h"
#include "pios/keys.h"
#include "sdk/graphics.h"
#include "sdk/layout.h"

PIOS_PACKAGE_VERSION(CLI_VERSION);

int draw(const struct screen_v2 *s);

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

__attribute__((noreturn)) void _start(int argc, char **argv, char **envp)
{
    env_init(envp);
    if (argc == 2 && cli_info("torus", argv[1],
                              "torus\n2 mesh, 3 pace, right softkey exits.", 1)) sys_exit(0);
    if (argc != 1) { err_text("usage: torus"); sys_exit(2); }
    int fb = display_open("torus");
    if (fb < 0) sys_exit(1);
    int fd = sys_open("/dev/input0", O_RDONLY);
    if (fd < 0) { put_err(fd); sys_exit(1); }

    struct input_poll poll;
    struct keys keys = {0};
    int rc = sys_ioctl(fd, INPUTIO_POLL, &poll);
    if (rc < 0 || sys_ioctl(fb, FBIO_IMMEDIATE, (void *)1)) {
        err_text("torus: current PiOS realtime display ABI required");
        sys_exit(1);
    }

    uint32_t last = poll.now_ms;
    enum { LEGACY_INTERVAL_MS = 80, LEGACY_IDLE_MS = 10 };
    int pace = VUI2_ANIMATE_FAST;
    for (;;) {
        for (unsigned n = 0; rc > 0 && n < 32; ++n) {
            handle_key(&keys, &poll.event);
            rc = sys_ioctl(fd, INPUTIO_POLL, &poll);
        }
        if (rc < 0) { put_err(rc); sys_exit(1); }

        uint32_t now = poll.now_ms;
        if (pace == VUI2_ANIMATE_FAST || now - last >= LEGACY_INTERVAL_MS) {
            struct screen_v2 surface = {
                .text = {.line = line, .key = draw_key(&keys), .width = FB_WIDTH},
                .pixel = pixel, .height = FB_HEIGHT, .frame_ms = now,
            };
            clear();
            pace = draw(&surface);
            if (pace < 0 || sys_write(fb, pixels, sizeof pixels) != FB_BYTES) {
                err_text("torus: frame submission failed");
                sys_exit(1);
            }
            last = now;
            /* Like the old VUIF host: service input/display after each draw,
             * with no timer-based delay in the fast mode. */
            svc3(SYS_YIELD, 0, 0, 0);
        } else {
            unsigned remaining = LEGACY_INTERVAL_MS - (now - last);
            svc3(SYS_SLEEP_MS, remaining < LEGACY_IDLE_MS ? remaining : LEGACY_IDLE_MS, 0, 0);
        }
        if (!rc) rc = sys_ioctl(fd, INPUTIO_POLL, &poll);
    }
}
