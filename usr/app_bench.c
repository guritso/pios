/* Standalone PiOS benchmark: fixed work, timed stress, or continuous stress. */
#define CLI_VERSION "1.1.0"
#include "cli.h"
#include "pios/bin.h"
PIOS_PACKAGE_VERSION(CLI_VERSION);

enum { MAX_KI = 16384, DEFAULT_SECONDS = 5, MAX_SECONDS = 5,
       STRESS_BATCH = 1u << 18, EMU_BATCH = 1u << 18, STRESS_MAX = 1u << 27 };

struct sample {
    unsigned ms;
    int tenths;
};

static int digit(char c) { return c >= '0' && c <= '9'; }

static int cpu_sample(unsigned pid, struct sample *sample)
{
    char report[OUT_CAP];
    if (svc3(SYS_CPU, (uint32_t)(uintptr_t)report, sizeof report, 0) != 0)
        return 0;
    const char *p = report;
    while (*p) {
        while (*p && *p != '\n')
            ++p;
        if (!*p)
            break;
        ++p;
        unsigned row = 0;
        while (digit(*p))
            row = row * 10 + (unsigned)(*p++ - '0');
        if (row != pid || *p != ' ')
            continue;
        const char *load = ++p;
        while (*p && *p != '\n' && *p != ' ')
            ++p;
        if (*p != ' ' || !digit(p[1]))
            return 0;

        sample->tenths = -1;
        unsigned percent = 0;
        const char *q = load;
        while (q < p && digit(*q))
            percent = percent * 10 + (unsigned)(*q++ - '0');
        if (q != load && p - q == 2 && q[0] == '.' && digit(q[1]) &&
            percent <= 100 && (percent < 100 || q[1] == '0'))
            sample->tenths = (int)(percent * 10 + (unsigned)(q[1] - '0'));

        ++p;
        unsigned value = 0;
        while (digit(*p))
            value = value * 10 + (unsigned)(*p++ - '0');
        if (*p != ' ')
            return 0;
        sample->ms = value;
        return 1;
    }
    return 0;
}

static int uptime(unsigned *value)
{
    char buf[24];
    int fd = sys_open("/proc/uptime", O_RDONLY);
    if (fd < 0) return 0;
    int n = sys_read(fd, buf, sizeof buf - 1);
    sys_close(fd);
    if (n <= 0) return 0;
    int i = 0;
    while (i < n && digit(buf[i])) i++;
    buf[i] = 0;
    return i && parse_u32(buf, value);
}

static uint32_t mix(uint32_t x, unsigned begin, unsigned end)
{
    for (unsigned i = begin; i < end; ++i) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        x = x * 0x85ebca6bu + i;
    }
    return x;
}

__attribute__((noreturn)) void _start(int argc, char **argv)
{
    if (argc == 2 && cli_info("bench", argv[1], "bench [KI]\n  bench stress [SECONDS]\n  bench stress forever\nKI ranges from 1 to 16384.\nUse 1 to 5 seconds.", 1))
        sys_exit(0);
    unsigned seconds = DEFAULT_SECONDS, ki = 0;
    int stress = argc == 1 || (argc >= 2 && str_eq(argv[1], "stress"));
    int forever = stress && argc == 3 && str_eq(argv[2], "forever");
    if (!forever && ((stress && (argc > 3 || (argc == 3 && (!parse_u32(argv[2], &seconds) ||
                                              seconds < 1 || seconds > MAX_SECONDS)))) ||
        (!stress && (argc != 2 || !parse_u32(argv[1], &ki) || ki < 1 || ki > MAX_KI)))) {
        err_text("usage: bench [stress [1..5 seconds|forever] | 1..16384 Ki iterations]\n");
        sys_exit(argc == 2 && str_eq(argv[1], "-h") ? 0 : 2);
    }

    if (forever) {
        uint32_t state = 0x9e3779b9u;
        unsigned last, now, count = 0;
        if (!uptime(&last)) { put_err(-EIO_); sys_exit(1); }
        put("CPU stress started\n");
        for (;;) {
            state = mix(state, 0, 4096);
            count += 4096;
            if (!uptime(&now)) { put_err(-EIO_); sys_exit(1); }
            if (now - last < 1000) continue;
            char line[96] = "";
            unsigned n = 0;
            append_uint(line, &n, sizeof line, count);
            append_text(line, &n, sizeof line, " iterations in ");
            append_uint(line, &n, sizeof line, now - last);
            append_text(line, &n, sizeof line, " ms, checksum ");
            append_uint(line, &n, sizeof line, state);
            append_char(line, &n, sizeof line, '\n');
            put(line);
            last = now;
            count = 0;
        }
    }

    unsigned pid = (unsigned)svc3(SYS_GETPID, 0, 0, 0);
    struct sample first = {0, -1}, last = {0, -1};
    int timed = cpu_sample(pid, &first), peak = -1, capped = 0;
    unsigned count = 0;
    uint32_t x = 0x9e3779b9u;
    if (stress && timed) {
        last = first;
        unsigned target = seconds * 1000, stale = 0, batch = STRESS_BATCH;
        do {
            unsigned next = count + batch;
            if (next > STRESS_MAX)
                next = STRESS_MAX;
            x = mix(x, count, next);
            count = next;
            unsigned prev = last.ms;
            timed = cpu_sample(pid, &last);
            if (!timed)
                break;
            if (last.tenths > peak)
                peak = last.tenths;
            if (last.tenths < 0 && last.ms > prev && batch < STRESS_BATCH * 16)
                batch *= 2;
            stale = last.ms == prev ? stale + 1 : 0;
        } while (last.ms - first.ms < target && count < STRESS_MAX && stale < 3);
        capped = timed && last.ms - first.ms < target;
    } else {
        count = stress ? EMU_BATCH : ki << 10;
        x = mix(x, 0, count);
        timed = timed && cpu_sample(pid, &last);
        peak = last.tenths;
    }
    unsigned dt = last.ms - first.ms;

    char out[192] = "";
    unsigned used = 0;
    append_text(out, &used, sizeof out, stress ? "CPU stress: " : "CPU bench: ");
    append_uint(out, &used, sizeof out, count);
    append_text(out, &used, sizeof out, " iterations\nchecksum: ");
    append_uint(out, &used, sizeof out, x);
    if (!timed)
        append_text(out, &used, sizeof out, "\nCPU timing unavailable");
    else if (!dt)
        append_text(out, &used, sizeof out, "\nBelow timer resolution; use more iterations");
    else {
        append_text(out, &used, sizeof out, "\nCPU: ");
        append_uint(out, &used, sizeof out, dt);
        append_text(out, &used, sizeof out, " ms | ");
        append_uint(out, &used, sizeof out, count / dt);
        append_text(out, &used, sizeof out, " kiter/s");
        if (peak >= 0) {
            append_text(out, &used, sizeof out, "\nPeak bench CPU: ");
            unsigned whole = 0;
            while (peak >= 10) {
                ++whole;
                peak -= 10;
            }
            append_uint(out, &used, sizeof out, whole);
            append_char(out, &used, sizeof out, '.');
            append_char(out, &used, sizeof out, (char)('0' + peak));
            append_char(out, &used, sizeof out, '%');
        }
    }
    if (capped)
        append_text(out, &used, sizeof out, "\nStopped at safety limit");
    append_char(out, &used, sizeof out, '\n');
    put(out);
    sys_exit(capped ? 1 : 0);
}
