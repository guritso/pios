#define CLI_VERSION "1.0.0"
#include "cli.h"
#include "env.h"
#include "pios/bin.h"
#include "pios/overlay.h"

PIOS_PACKAGE_VERSION(CLI_VERSION);

enum { W = 32, H = 14 };

static struct {
    struct pios_overlay_frame frame;
    uint16_t pixel[H][W];
} badge = {
    .frame = {
        .version = PIOS_OVERLAY_VERSION, .format = PIOS_OVERLAY_RGB565,
        .x = 4, .y = 109, .width = W, .height = H,
    },
};
_Static_assert(sizeof badge.frame == PIOS_OVERLAY_HEADER_BYTES, "overlay header ABI");
_Static_assert(sizeof badge == PIOS_OVERLAY_HEADER_BYTES + W * H * 2, "overlay packet ABI");

__attribute__((noreturn)) void _start(int argc, char **argv, char **envp)
{
    env_init(envp);
    if (argc == 2 && cli_info("overlay-demo", argv[1], "overlay-demo\n"
            "Show a four-second RGB565 overlay on the Vita.", 1))
        sys_exit(0);
    if (argc != 1) { err_text("usage: overlay-demo"); sys_exit(2); }
    const char *display = getenv("DISPLAY");
    if (!display || !str_eq(display, ":0")) {
        err_text("overlay-demo: set DISPLAY=:0 to choose the Vita display");
        sys_exit(1);
    }

    int fd = sys_open("/dev/overlay0", O_WRONLY);
    if (fd < 0) { put_err(fd); sys_exit(1); }

    static const uint16_t colors[] = {0x3dfe, 0x5e8d, 0xff4a};
    for (unsigned y = 0; y < H; ++y) {
        for (unsigned x = 0; x < W; ++x) {
            int border = x == 0 || x + 1 == W || y == 0 || y + 1 == H;
            int bar = x >= 4 && x < W - 4 && y >= 4 && y < H - 4;
            badge.pixel[y][x] = border ? 0xf7df : bar ? colors[(x - 4) / 8] : 0x10a3;
        }
    }
    int rc = sys_write(fd, &badge, sizeof badge);
    if (rc != (int)sizeof badge) {
        put_err(rc < 0 ? rc : -EIO_);
        sys_exit(1);
    }
    svc3(SYS_SLEEP_MS, 4000, 0, 0);
    sys_exit(sys_close(fd) < 0);
}
