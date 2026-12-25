#define CLI_VERSION "1.1.0"
#include "cli.h"
#include "graphics.h"
#include "pios/bin.h"
#include "pios/display.h"
#include "pios/input.h"
#include "pios/keys.h"
PIOS_PACKAGE_VERSION(CLI_VERSION);

static uint16_t canvas[FB_WIDTH * FB_HEIGHT];
static unsigned sw=FB_WIDTH,sh=FB_HEIGHT;

static int draw(int fd, int sun)
{
    unsigned geo=display_surface_geometry(fd);
    sw=DISPLAY_GEOMETRY_WIDTH(geo); sh=DISPLAY_GEOMETRY_HEIGHT(geo);
    const int sun_x=(int)((sw*107+80)/160), horizon=(int)sh-67;
    for (unsigned y = 0; y < sh; y++) {
        int dy=(int)y-sun;
        uint16_t sky=sh==FB_HEIGHT ? ((5 + (y >> 2)) << 11) | ((8 + (y >> 1)) << 5) | 25 : ((5 + (y * 25 / sh)) << 11) | ((8 + (y * 55 / sh)) << 5) | 25;
        for (unsigned x = 0; x < sw; x++) {
            int dx=(int)x-sun_x;
            int ridge = (x + 17) & 63;
            int near = (x + 46) & 127;
            uint16_t color = sky;
            if (dx * dx + dy * dy <= 256) color = 0xffb0;
            if ((int)y > horizon + (ridge < 32 ? ridge : 63 - ridge)) color = 0x6250;
            if ((int)y > horizon + 14 + ((near < 64 ? near : 127 - near) >> 1)) color = 0x2930;
            if ((int)y > horizon + 42) color = (y & 3) ? 0x194c : 0x21ef;
            if ((int)y > horizon + 42 && (y & 1) && (unsigned)(dx * dx) < 30 + ((y * 73) & 255)) color = 0xfdca;
            canvas[y*sw+x] = color;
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
    put("sky: opened :0\n");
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
