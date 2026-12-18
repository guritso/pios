/* CPU windows are per monitor. Keep the working set within the two-page
 * user stack. ps walks the entire PID cursor regardless of display height. */
struct baseline { unsigned pid, when, ms; };
struct visible_row { struct procstat proc; int load; };
enum { VIEW_ROWS = 32, SAMPLE_ROWS = 128 };

static void field(unsigned n, unsigned width)
{
    unsigned len = 1;
    for (unsigned i = n; i >= 10; i /= 10) ++len;
    while (len++ < width) put(" ");
    put_uint(n);
}

static void process_line(const struct procstat *r, int load)
{
    field(r->pid, 5);
    field(r->ppid, 6);
    put(" ");
    put(r->state == PROC_STOPPED ? "T" : r->state == PROC_ZOMBIE ? "Z" :
        r->state == PROC_BLOCKED ? "S" : "R");
    if (load < 0) put("      -");
    else {
        field((unsigned)load/10, 5); put(".");
        put_uint((unsigned)load - (unsigned)load/10*10);
    }
    if (r->timed) field(r->ms, 10); else put("         -");
    field(r->kib, 6);
    field(r->ticks, 9);
    put(" ");
    if (r->tty < 0) put("-");
    else if (r->tty < 2) put(r->tty ? "remote" : "tty1");
    else { put("pts"); put_uint(r->tty - 1); }
    put(" "); put(r->name); put("\n");
}

static void process_table(unsigned height)
{
    static struct baseline samples[SAMPLE_ROWS];
    struct visible_row rows[VIEW_ROWS];
    unsigned shown = 0, cursor = 0;
    put("  PID  PPID S   %CPU   CPU(ms)   KiB    TICKS TTY COMMAND\n");
    if (height > VIEW_ROWS) height = VIEW_ROWS;
    for (;;) {
        struct procstat p;
        int rc = svc3(SYS_PROCSTAT, cursor, (uintptr_t)&p, 0);
        if (rc < 0) { fail(rc); return; }
        if (!rc) break;
        cursor = p.pid;
        if (!height) { process_line(&p, -1); continue; }
        int load = -1;
        struct baseline *prev = samples + p.pid % SAMPLE_ROWS;
        unsigned dt = p.when - prev->when, work = p.ms - prev->ms;
        if (p.timed && prev->pid == p.pid && dt >= 100 && dt <= 3600000 && work <= dt)
            load = (work * 1000u + dt/2)/dt;
        *prev = (struct baseline){p.pid, p.when, p.ms};
        unsigned at = shown;
        while (at && rows[at-1].load < load) {
            if (at < height) rows[at] = rows[at-1];
            at--;
        }
        if (at < height) {
            rows[at].proc = p;
            rows[at].load = load;
            if (shown < height) shown++;
        }
    }
    for (unsigned i = 0; i < shown; ++i) process_line(&rows[i].proc, rows[i].load);
}

static void monitor(void)
{
    do {
        struct winsize size;
        if (sys_ioctl(1, TIOCGWINSZ, &size)) { fail(-EIO_); return; }
        put("\033[H\033[2Jtop ");
        if (read_all("/proc/uptime", cbuf, sizeof cbuf) >= 0) put(cbuf);
        put("\n");
        if (!sys_cpu()) {
            for (char *s = cbuf; *s; s++)
                if (*s == '\n') { *s = 0; break; }
            put(cbuf); put("\n");
        }
        if (!svc3(SYS_RAM, (uintptr_t)cbuf, sizeof cbuf, 0)) {
            put("RAM KiB (total used free) ");
            put(cbuf + 4); put("\n");
        }
        if (!svc3(SYS_SWAP, SWAP_OP_STATUS, (uintptr_t)cbuf, sizeof cbuf)) {
            put(cbuf); put("\n");
        }
        process_table(size.ws_row > 6 ? size.ws_row - 6 : 1);
    } while (success && !svc3(SYS_SLEEP_MS, 1000, 0, 0));
}
