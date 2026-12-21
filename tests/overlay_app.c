/* Real user-mode fixture. See tests/overlay.py. */
#include "env.h"
#include "pios/display.h"
#include "pios/overlay.h"

#define DEVICE "/dev/overlay0"
#define SELF "/sd/overlay-probe"
#define HEADER { .version = PIOS_OVERLAY_VERSION, .format = PIOS_OVERLAY_RGB565 }

static const struct pios_overlay_frame hide = HEADER;
static struct {
    struct pios_overlay_frame frame;
    uint16_t pixels[6];
} packet = {
    .frame = { .version = PIOS_OVERLAY_VERSION, .format = PIOS_OVERLAY_RGB565,
               .x = 8, .y = 11, .width = 3, .height = 2 },
    .pixels = {0xf800, 0x07e0, 0x001f, 0xffff, 0xffe0, 0x07ff},
};
_Static_assert(sizeof packet == PIOS_OVERLAY_HEADER_BYTES + 12, "overlay packet ABI");

static void expect(int truth, int code) { if (!truth) sys_exit(code); }
static void sleep_ms(unsigned ms) { svc3(SYS_SLEEP_MS, ms, 0, 0); }

static void exercise(void)
{
    int query = sys_open(DEVICE, O_RDONLY);
    expect(query >= 0 && sys_ioctl(query, OVERLAYIO_GET_OWNER, 0) == 0, 10);
    expect(sys_ioctl(query, OVERLAYIO_GET_OWNER, (void *)1) == -EINVAL_, 41);
    expect(sys_write(query, &hide, sizeof hide) == -EBADF_, 42);
    struct display_status d;
    struct display_timing t;
    expect((int)svc3(SYS_DISPLAY_STATS, DISPLAY_STATS_STATUS, (uintptr_t)&d, sizeof d) == 0 &&
           d.version == DISPLAY_STATUS_VERSION && (d.flags & DISPLAY_GRAPHICS), 43);
    expect((int)svc3(SYS_DISPLAY_STATS, DISPLAY_STATS_TIMING, (uintptr_t)&t, sizeof t) == 0 &&
           t.version == DISPLAY_TIMING_VERSION, 44);
    for (unsigned op = 1; op < DISPLAY_STATS_TIMING; op++)
        expect((int)svc3(SYS_DISPLAY_STATS, op, (uintptr_t)&d, sizeof d) == -EINVAL_, 45);
    expect((int)svc3(SYS_DISPLAY_STATS, DISPLAY_STATS_STATUS, (uintptr_t)&t, sizeof t) == -EINVAL_, 46);
    expect(sys_open(DEVICE, O_RDWR) == -EINVAL_, 11);
    expect(sys_open(DEVICE, O_WRONLY | O_DIRECTORY) == -ENOTDIR_, 12);
    int fd = sys_open(DEVICE, O_WRONLY);
    expect(fd >= 0, 13);
    int own = (int)svc3(SYS_GETPID, 0, 0, 0);
    expect(own > 0 && sys_ioctl(query, OVERLAYIO_GET_OWNER, 0) == own, 47);
    expect(sys_ioctl(fd, OVERLAYIO_GET_OWNER, 0) == -EBADF_, 48);
    expect(sys_close(query) == 0, 49);
    query = sys_open(DEVICE, O_RDONLY);
    expect(query >= 0 && sys_ioctl(query, OVERLAYIO_GET_OWNER, 0) == own, 50);
    expect(sys_close(query) == 0, 51);
    expect(sys_open(DEVICE, O_WRONLY) == -EBUSY_, 14);
    expect(svc3(SYS_DUP, fd, (uint32_t)-1, 0) == -EINVAL_, 15);
    char c;
    expect(sys_read(fd, &c, 1) == -EBADF_, 16);
    expect(sys_lseek(fd, 0, SEEK_SET_) == -EINVAL_, 17);

    char number[12] = {0};
    unsigned used = 0;
    append_uint(number, &used, sizeof number, fd);
    char *args[] = {"overlay-probe", "child", number, 0};
    int child = spawnve(SELF, 3, args, environ), status;
    expect(child > 0 && sys_wait(child, &status) == child && status == 0, 18);

    expect(sys_write(fd, &packet, sizeof packet) == (int)sizeof packet, 19);
    expect(sys_write(fd, 0, 0) == 0, 20);
    packet.pixels[0] = 0x5555;
    expect(sys_write(fd, &packet, sizeof packet - 1) == -EINVAL_, 21);
    packet.frame.version = 2;
    expect(sys_write(fd, &packet, sizeof packet) == -EINVAL_, 22);
    packet.frame.version = PIOS_OVERLAY_VERSION;
    packet.frame.format = 2;
    expect(sys_write(fd, &packet, sizeof packet) == -EINVAL_, 23);
    packet.frame.format = PIOS_OVERLAY_RGB565;
    packet.frame.reserved = 1;
    expect(sys_write(fd, &packet, sizeof packet) == -EINVAL_, 24);
    packet.frame.reserved = 0;
    packet.frame.x = 158;
    expect(sys_write(fd, &packet, sizeof packet) == -EINVAL_, 25);
    packet.frame.x = 8;
    packet.frame.y = 127;
    expect(sys_write(fd, &packet, sizeof packet) == -EINVAL_, 26);
    packet.frame.y = 11;
    packet.frame.width = 0;
    expect(sys_write(fd, &packet, PIOS_OVERLAY_HEADER_BYTES) == -EINVAL_, 27);
    packet.frame.width = 3;
    packet.pixels[0] = 0xf800;
    sleep_ms(500);

    packet.frame.x = 20;
    expect(sys_write(fd, &packet, sizeof packet) == (int)sizeof packet, 28);
    sleep_ms(300);
    expect(sys_write(fd, &hide, sizeof hide) == (int)sizeof hide, 29);
    sleep_ms(400);

    /* Leave pixels on-screen and let process teardown release the device. */
    expect(sys_write(fd, &packet, sizeof packet) == (int)sizeof packet, 30);
    sleep_ms(300);
}

__attribute__((noreturn)) void _start(int argc, char **argv, char **envp)
{
    env_init(envp);
    if (argc == 1) {
        /* Launched with a tty number but no admitted shell as an ancestor. */
        expect(sys_open(DEVICE, O_WRONLY) == -EACCES_, 31);
        expect(sys_open(DEVICE, O_RDONLY) == -EACCES_, 52);
    } else if (str_eq(argv[1], "base")) {
        static uint16_t base[FB_WIDTH * FB_HEIGHT];
        int fd = sys_open("/dev/fb0", O_WRONLY);
        expect(fd >= 0 && sys_open("/dev/input0", O_RDONLY) >= 0, 32);
        for (unsigned i = 0; i < FB_WIDTH * FB_HEIGHT; ++i) base[i] = 0x1144;
        expect(sys_write(fd, base, sizeof base) == (int)sizeof base, 33);
        sleep_ms(60000);
    } else if (str_eq(argv[1], "busy")) {
        expect(sys_open(DEVICE, O_WRONLY) == -EBUSY_, 34);
    } else if (str_eq(argv[1], "exercise")) {
        exercise();
    } else if (str_eq(argv[1], "exec")) {
        int fd = sys_open(DEVICE, O_WRONLY);
        expect(fd >= 0, 35);
        char number[12] = {0};
        unsigned used = 0;
        append_uint(number, &used, sizeof number, fd);
        char *args[] = {"overlay-probe", "after-exec", number, 0};
        execve(SELF, args, environ);
        sys_exit(36);
    } else if (argc == 3 && (str_eq(argv[1], "child") || str_eq(argv[1], "after-exec"))) {
        unsigned fd;
        expect(parse_u32(argv[2], &fd), 37);
        expect(sys_write((int)fd, &hide, sizeof hide) == -EBADF_, 38);
        if (str_eq(argv[1], "child")) {
            expect(sys_open(DEVICE, O_WRONLY) == -EBUSY_, 39);
        } else {
            int fresh = sys_open(DEVICE, O_WRONLY);
            expect(fresh >= 0 && sys_close(fresh) == 0, 40);
        }
    } else sys_exit(2);
    sys_exit(0);
}
