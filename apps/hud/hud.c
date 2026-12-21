#define CLI_VERSION "2.0.0"
#include "cli.h"
#include "pios/bin.h"
#include "pios/display.h"
#include "pios/overlay.h"

PIOS_PACKAGE_VERSION(CLI_VERSION);

#define DEVICE "/dev/overlay0"
enum { HUD_W = 56, HUD_H = 19, SAMPLE_MS = 200, PAINT_TICKS = 1000 / SAMPLE_MS };
enum action { STATUS, ON, OFF, TOGGLE };

static struct {
    struct pios_overlay_frame frame;
    uint16_t pixels[HUD_H][HUD_W];
} packet = {
    .frame = {
        .version = PIOS_OVERLAY_VERSION, .format = PIOS_OVERLAY_RGB565,
        .x = FB_WIDTH - HUD_W - 2, .y = 2, .width = HUD_W, .height = HUD_H,
    },
};
static const struct pios_overlay_frame hide = {
    .version = PIOS_OVERLAY_VERSION, .format = PIOS_OVERLAY_RGB565,
};
_Static_assert(sizeof packet == PIOS_OVERLAY_HEADER_BYTES + HUD_W * HUD_H * 2,
               "overlay packet layout");

static __attribute__((noreturn)) void fail(const char *msg)
{
    err_text(msg);
    sys_exit(1);
}

static int overlay_pid(void)
{
    int fd = sys_open(DEVICE, O_RDONLY);
    if (fd < 0) return fd;
    int owner = sys_ioctl(fd, OVERLAYIO_GET_OWNER, 0);
    sys_close(fd);
    return owner;
}

static int hud_process(int pid, struct procstat *row)
{
    if (pid <= 0) return 0;
    int rc = svc3(SYS_PROCSTAT, (unsigned)pid - 1, (uintptr_t)row, 0);
    return rc == 1 && (int)row->pid == pid && row->state != PROC_ZOMBIE &&
           (str_eq(row->name, "hud") || str_eq(row->name, "hud.elf"));
}

static void stop_hud(int pid)
{
    struct procstat row;
    /* This is an accident guard, not authentication. The kernel currently
     * reports the executable basename, so only recognize the HUD's names. */
    if (!hud_process(pid, &row) || overlay_pid() != pid)
        fail("hud: overlay is not owned by HUD; left unchanged");
    int rc = svc3(SYS_KILL, pid, SIGTERM, 0);
    if (rc < 0) { put_err(rc); sys_exit(1); }
    /* SIGTERM is delivered on resume. Continue a stopped HUD only once its
     * termination is pending, and revalidate before signaling it again. */
    if (row.state == PROC_STOPPED && overlay_pid() == pid && hud_process(pid, &row))
        svc3(SYS_KILL, pid, SIGCONT, 0);

    for (unsigned n = 0; n < 20; ++n) {
        int owner = overlay_pid();
        if (owner < 0) { put_err(owner); sys_exit(1); }
        if (owner != pid) { put("HUD stopped\n"); return; }
        svc3(SYS_SLEEP_MS, 20, 0, 0);
    }
    fail("hud: termination requested; overlay not released yet");
}

static int display_read(struct display_status *status)
{
    int rc = svc3(SYS_DISPLAY_STATS, DISPLAY_STATS_STATUS, (uintptr_t)status, sizeof *status);
    return rc ? rc : status->version == DISPLAY_STATUS_VERSION ? 0 : -EINVAL_;
}

static void status_text(int pid, int ours)
{
    struct display_status s;
    int rc = display_read(&s);
    if (rc < 0) { put_err(rc); sys_exit(1); }

    put(ours ? "HUD on" : "HUD off");
    if (pid > 0 && !ours) put(" (overlay occupied by another app)");
    else if (ours && !(s.flags & DISPLAY_GRAPHICS)) put(" (visible in graphics apps)");
    if (s.flags & DISPLAY_GRAPHICS) {
        put("\n"); put_uint(s.frames); put(" frames, ");
        put_uint(s.fps); put(" FPS");
        if (s.frame_ms) { put(", "); put_uint(s.frame_ms); put(" ms last frame"); }
        put("\nRAM "); put_uint(s.ram_kib); put(" KiB");
        if (s.flags & DISPLAY_CPU_VALID) {
            put(", app CPU "); put_uint(s.cpu_percent); put("%");
        }
    }
    struct display_timing t;
    rc = svc3(SYS_DISPLAY_STATS, DISPLAY_STATS_TIMING, (uintptr_t)&t, sizeof t);
    if (!rc && t.version == DISPLAY_TIMING_VERSION) {
        put("\nDisplay "); put_uint(t.submitted); put(" started, ");
        put_uint(t.completed); put(" completed, ");
        put_uint(t.timeouts); put(" timeouts");
        if (t.mode) {
            put("\nLast "); put(t.mode == DISPLAY_SCANOUT_LCDC ? "LCDC" : "PIO");
            put(": prepare "); put_uint(t.prepare_ms);
            put(" ms, start "); put_uint(t.start_ms);
            put(" ms, done "); put_uint(t.done_ms); put(" ms");
        }
    }
    put("\n");
}

/* The original three-by-five glyphs, now rasterized in the package. */
#define G(a,b,c,d,e) (((a)<<12)|((b)<<9)|((c)<<6)|((d)<<3)|(e))
static unsigned glyph(char ch)
{
    static const uint16_t digits[] = {
        G(7,5,5,5,7), G(2,6,2,2,7), G(7,1,7,4,7), G(7,1,7,1,7), G(5,5,7,1,1),
        G(7,4,7,1,7), G(7,4,7,5,7), G(7,1,2,2,2), G(7,5,7,5,7), G(7,5,7,1,7),
    };
    if (ch >= '0' && ch <= '9') return digits[ch - '0'];
    switch (ch) {
    case 'A': return G(2,5,7,5,5);
    case 'C': return G(7,4,4,4,7);
    case 'F': return G(7,4,6,4,4);
    case 'K': return G(5,5,6,5,5);
    case 'M': return G(7,5,5,5,5);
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

static void draw_text(unsigned at, const char *text, uint16_t color)
{
    for (unsigned col = 2; *text && col + 3 < HUD_W; col += 4, ++text) {
        unsigned bits = glyph(*text);
        for (unsigned y = 0; y < 5; ++y)
            for (unsigned x = 0; x < 3; ++x)
                if (bits & (1u << (14 - (y * 3 + x))))
                    packet.pixels[at + y][col + x] = color;
    }
}

static void render(const struct display_status *s)
{
    for (unsigned y = 0; y < HUD_H; ++y)
        for (unsigned x = 0; x < HUD_W; ++x)
            packet.pixels[y][x] = 0x0863;

    char line[24];
    unsigned used = 0;
    append_uint(line, &used, sizeof line, s->fps > 999 ? 999 : s->fps);
    append_text(line, &used, sizeof line, "FPS ");
    if (s->frame_ms && s->frame_ms <= 999) append_uint(line, &used, sizeof line, s->frame_ms);
    else append_char(line, &used, sizeof line, '-');
    append_text(line, &used, sizeof line, "MS");
    draw_text(1, line, 0x77fa);

    used = 0;
    append_text(line, &used, sizeof line, "RAM ");
    append_uint(line, &used, sizeof line, s->ram_kib);
    append_char(line, &used, sizeof line, 'K');
    draw_text(7, line, 0xffff);

    if (s->flags & DISPLAY_CPU_VALID) {
        used = 0;
        append_text(line, &used, sizeof line, "CPU ");
        append_uint(line, &used, sizeof line, s->cpu_percent);
        append_char(line, &used, sizeof line, '%');
        draw_text(13, line, 0xffff);
    }
}

static int changed(const struct display_status *a, const struct display_status *b)
{
    return a->fps != b->fps || a->frame_ms != b->frame_ms ||
           a->ram_kib != b->ram_kib ||
           ((a->flags ^ b->flags) & DISPLAY_CPU_VALID) ||
           ((a->flags & DISPLAY_CPU_VALID) && a->cpu_percent != b->cpu_percent);
}

static __attribute__((noreturn)) void run_hud(void)
{
    struct display_status current, last = {0};
    int rc = display_read(&current);
    if (rc < 0) { put_err(rc); sys_exit(1); }
    int fd = sys_open(DEVICE, O_WRONLY);
    if (fd < 0) { put_err(fd); sys_exit(1); }
    /* This overlay deliberately belongs to the attached shell session. */
    svc3(SYS_SIGACTION, SIGHUP, 0, 0);
    svc3(SYS_SIGACTION, SIGTERM, 0, 0);
    put("HUD on\n");
    int visible = 0;
    unsigned paint_ticks = PAINT_TICKS;
    for (;;) {
        if (current.flags & DISPLAY_GRAPHICS) {
            if (!visible || current.frames < last.frames ||
                (paint_ticks >= PAINT_TICKS && changed(&current, &last))) {
                render(&current);
                rc = sys_write(fd, &packet, sizeof packet);
                if (rc != (int)sizeof packet) break;
                last = current;
                paint_ticks = 0;
                visible = 1;
            }
        } else if (visible) {
            rc = sys_write(fd, &hide, sizeof hide);
            if (rc != (int)sizeof hide) break;
            visible = 0;
        }

        svc3(SYS_SLEEP_MS, SAMPLE_MS, 0, 0);
        if (paint_ticks < PAINT_TICKS) ++paint_ticks;
        rc = display_read(&current);
        if (rc < 0) break;
    }
    sys_close(fd);
    put_err(rc < 0 ? rc : -EIO_);
    sys_exit(1);
}

__attribute__((noreturn)) void _start(int argc, char **argv)
{
    static const char usage[] = "hud [on|off|toggle|status]\n"
        "Use 'hud on &' to return to the shell while the HUD runs.";
    int action = STATUS;
    if (argc == 2) {
        if (cli_info("hud", argv[1], usage, 1)) sys_exit(0);
        if (str_eq("on", argv[1])) action = ON;
        else if (str_eq("off", argv[1])) action = OFF;
        else if (str_eq("toggle", argv[1])) action = TOGGLE;
        else if (!str_eq("status", argv[1])) action = -1;
    } else if (argc != 1) action = -1;
    if (action < 0) {
        put("Usage: "); put(usage); put("\n");
        sys_exit(2);
    }

    int pid = overlay_pid();
    if (pid == -ENOENT_ || pid == -ENOTTY_ || pid == -ENOSYS_ || pid == -EINVAL_)
        fail("hud: requires the userspace overlay API");
    if (pid < 0) { put_err(pid); sys_exit(1); }

    struct procstat row;
    int ours = hud_process(pid, &row);
    if (action == STATUS) status_text(pid, ours);
    else if (action == OFF || (action == TOGGLE && pid > 0)) {
        if (!pid) put("HUD off\n");
        else stop_hud(pid);
    } else if (ours) put("HUD already on\n");
    else if (pid > 0) fail("hud: overlay is in use by another app");
    else run_hud();
    sys_exit(0);
}
