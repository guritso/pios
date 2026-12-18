#include "cli.h"
#include "graphics.h"
#include "pios/bin.h"
#include "pios/display.h"
#include "pios/input.h"
#include "pios/keys.h"
PIOS_PACKAGE_VERSION(CLI_VERSION);

static uint16_t canvas[FB_HEIGHT][FB_WIDTH];

static int draw(int fd, int sun)
{
    for (int y = 0; y < FB_HEIGHT; y++) {
        for (int x = 0; x < FB_WIDTH; x++) {
            int dx = x - 107, dy = y - sun;
            int ridge = (x + 17) & 63;
            int near = (x + 46) & 127;
            uint16_t color = ((5 + (y >> 2)) << 11) | ((8 + (y >> 1)) << 5) | 25;
            if (dx * dx + dy * dy <= 256) color = 0xffb0;
            if (y > 61 + (ridge < 32 ? ridge : 63 - ridge)) color = 0x6250;
            if (y > 75 + ((near < 64 ? near : 127 - near) >> 1)) color = 0x2930;
            if (y > 103) color = (y & 3) ? 0x194c : 0x21ef;
            if (y > 103 && (y & 1) && dx * dx < 30 + ((y * 73) & 255)) color = 0xfdca;
            canvas[y][x] = color;
        }
    }
    return sys_write(fd, canvas, sizeof canvas);
}

__attribute__((noreturn)) void _start(int argc, char **argv, char **envp)
{
    env_init(envp);
    if (argc == 2 && cli_info("sky", argv[1], "sky\nUp/down moves the sun.\nOK exits.", 1)) sys_exit(0);
    int fd = display_open("sky");
    if (fd < 0) sys_exit(1);
    int input = sys_open("/dev/input0", O_RDONLY);
    if (input < 0) { put_err(input); sys_exit(1); }
    put("sky: opened :0 (160x128)\n");
    int sun = 36;
    if (draw(fd, sun) != FB_BYTES) sys_exit(1);
    struct input_event e;
    while (sys_read(input, &e, sizeof e) == sizeof e) {
        if (e.type != INPUT_PRESS) continue;
        if (e.key == VITA_OK || e.key == '#') sys_exit(0);
        if (e.key == VITA_UP && sun > 16) sun -= 4;
        else if (e.key == VITA_DOWN && sun < 80) sun += 4;
        else continue;
        put("sky: sun y="); put_uint(sun); put("\n");
        if (draw(fd, sun) != FB_BYTES) sys_exit(1);
    }
    sys_exit(1);
}
