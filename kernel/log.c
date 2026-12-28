#include <stdio.h>
#include <string.h>
#include "pios.h"
#include "pios/proc.h"
#ifdef __arm__
#include "pios/storage.h"
#ifdef PIOS_NOR_BOOT
#include "boot/vita/board.h"
#endif
#endif

/* Cooperative, bounded and allocation-free. Only constant event names and
 * validated status codes belong here, never argv, filenames or payloads. */
enum { RECORDS = 64, WIDTH = 88 };
static char records[RECORDS][WIDTH];
static unsigned head, used, next_record;
#ifdef __arm__
enum { BOOT_NONE, BOOT_INIT, BOOT_LOGIN };
static int boot_console;

int console_boot_active(void) { return boot_console != BOOT_NONE; }
int console_boot_initializing(void) { return boot_console == BOOT_INIT; }

/* End the presentation on terminal input, explicit VT recovery or the
 * first submitted graphics frame. The boot rows never enter TTY history. */
void console_boot_handoff(void)
{
    if (boot_console != BOOT_LOGIN) return;
    boot_console = BOOT_NONE;
    console_boot_clear();
}

static unsigned boot_start, boot_clock;
extern uint32_t sys_timer_ms(void);

/* Startup status is presentation, not a fabricated kernel log record.
 * The normal refresh path owns the panel; reporting never waits for a frame. */
void console_boot_result(int result, const char *action, const char *name)
{
    /* Asynchronous completion after the login belongs only to dmesg and
     * service status. A running terminal must not acquire boot messages. */
    if (!boot_console) return;
    char line[WIDTH];
    snprintf(line, sizeof line, "%s %s %s",
             result < 0 ? "[FAILED]" : result > 0 ? "[....]" : "[ OK ]",
             action, name);
    console_boot_row(line, result, result < 0 ? 8 : 6);
}

void console_boot_status(int result, const char *action, const char *name)
{
    if (boot_console) console_boot_result(result, action, name);
}

__attribute__((noinline, used)) void console_boot_begin(void)
{
    if (platform == VITA_BOARD) {
        boot_start = sys_timer_ms();
        boot_clock = 1;
    }
    boot_console = BOOT_INIT;
    const char *source = "ARM emulator";
    if (platform == VITA_BOARD) {
#ifdef PIOS_NOR_BOOT
        unsigned token = REG32(0x143b0000);
        source = "unknown";
        if ((token & ~3u) == BOOT_MAGIC &&
            REG32(0x143b0004) == REG32(SLOT_ADDR(token & 1u) + 8)) {
            kernel_release=REG32(0x143b0004);
            source = token & 1u ? "NOR B" : "NOR A";
        }
#else
        source = "USB";
#endif
    }
    char line[WIDTH];
    snprintf(line, sizeof line, "PiOS boot %s", source);
    console_boot_row(platform == VITA_BOARD ? line : "PiOS ARM emulator", 0, 0);
    klog("kernel", "boot", source);
}

/* /etc is stored on the SD volume. Respect an empty MOTD and never create
 * or overwrite a file to display it. Stream text into the console history. */
__attribute__((noinline, used)) void console_motd(void)
{
    FIL f;
    fs_init();
    if (f_open(&f, "1:/etc/motd", FA_READ)) {
        output("Welcome to PiOS.");
        return;
    }
    char chunk[128], line[27];
    unsigned len = 0;
    UINT n;
    while (!f_read(&f, chunk, sizeof chunk, &n) && n) {
        for (unsigned i = 0; i < n; ++i) {
            char c = chunk[i];
            if (c == '\r') continue;
            if (c == '\n' || len == sizeof line - 1) {
                line[len] = 0;
                output(line);
                len = 0;
                if (c == '\n') continue;
            }
            line[len++] = c >= 32 && c <= 126 ? c : '?';
        }
    }
    if (len) {
        line[len] = 0;
        output(line);
    }
    f_close(&f);
}

/* Called from the first real scheduler iteration, after its ready event. */
void console_boot_end(void)
{
    if (!boot_console) return;
    /* Open the real login session before its first prompt is painted. */
    int rc = tty_vt_login(TTY_LOCAL);
    if (rc < 0) klog("tty1", "login", errno_text(rc));
    console_boot_status(rc < 0 ? rc : 0, rc < 0 ? "Start" : "Started", "tty1");
    /* Present the final real boot state if the display is available, but
     * never wait for a frame or for a service to change state. */
    refresh();
    /* The shell can still be restoring packages and choosing a session.
     * Keep genuine startup progress visible; MOTD/output belong to TTY. */
    boot_console = BOOT_LOGIN;
    console_motd();
    if (rc < 0) console_boot_handoff();
}
#else
/* The native command simulator has no LCD boot console. */
void console_boot_begin(void) {}
int console_boot_active(void) { return 0; }
int console_boot_initializing(void) { return 0; }
void console_boot_handoff(void) {}
void console_boot_end(void) {}
void console_motd(void) {}
void console_boot_status(int result, const char *action, const char *name)
{
    (void)result; (void)action; (void)name;
}
void console_boot_result(int result, const char *action, const char *name)
{
    (void)result; (void)action; (void)name;
}
#endif

__attribute__((used, noinline)) void log_commit(const char *line)
{
    strcpy(records[head], line);
    head = (head + 1) % RECORDS;
    next_record++;
    if (used < RECORDS)
        used++;
}

void klog(const char *source, const char *event, const char *status)
{
    char line[WIDTH];
    unsigned now = uptime_ms;
#ifdef __arm__
    if (boot_clock && platform == VITA_BOARD)
        now = sys_timer_ms() - boot_start;
#endif
    snprintf(line, sizeof line, "%u %s %s %s", now, source, event, status);
    line[WIDTH - 1] = 0;
    log_commit(line);
}

void log_read_skip(unsigned skip, char *out)
{
    if (skip >= used) {
        strcpy(out, "(empty)");
        return;
    }
    unsigned avail = used - skip;
    unsigned start = (head + RECORDS - avail) % RECORDS;
    unsigned size = 0;
    unsigned first_idx = avail;
    for (unsigned i = 0; i < avail; i++) {
        unsigned idx = (start + i) % RECORDS;
        const char *line = records[idx];
        unsigned need = (unsigned)strlen(line) + 1;
        if (size + need >= MSG - 24) {
            first_idx = avail - i;
            break;
        }
        size += (unsigned)sprintf(out + size, "%s\n", line);
    }
    if (first_idx < avail) {
        unsigned hidden = avail - first_idx;
        char prefix[32];
        int plen = sprintf(prefix, "[dmesg %u omitted]\n", hidden);
        if ((unsigned)plen + size < MSG) {
            memmove(out + plen, out, size + 1);
            memcpy(out, prefix, (size_t)plen);
            size += (unsigned)plen;
        }
    }
    if (size && out[size - 1] == '\n')
        out[size - 1] = 0;
}

/* Log stream cursors are serial numbers, not offsets into a moving ring.
 * Snapshot reports the first serial and count; a stale serial never returns
 * a later entry in that slot. Unsigned subtraction also handles wrap. */
int log_cursor(const char *arg, char *out)
{
    if (!strcmp(arg, "@snapshot")) {
        snprintf(out, MSG, "%u %u", next_record - used, used);
        return 0;
    }
    if (strncmp(arg, "@record:", 8) || !arg[8]) return -EINVAL_;
    unsigned serial = 0;
    for (arg += 8; *arg; arg++) {
        unsigned d = (unsigned)(*arg - '0');
        if (d > 9 || serial > (UINT32_MAX - d) / 10) return -EINVAL_;
        serial = serial * 10 + d;
    }
    unsigned distance = next_record - serial;
    if (!distance || distance > used) return -EAGAIN_;
    strcpy(out, records[(head + RECORDS - distance) % RECORDS]);
    return 0;
}

void log_read(const char *arg, char *out)
{
    unsigned skip = 0;
    for (; *arg; arg++) {
        if (*arg < '0' || *arg > '9' || skip > RECORDS) {
            strcpy(out, "EINVAL");
            return;
        }
        skip = 10 * skip + (*arg - '0');
    }
    log_read_skip(skip, out);
}
