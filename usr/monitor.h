#ifndef MONITOR_ENTER_ALT
#define MONITOR_ENTER_ALT() svc3(SYS_IOCTL, 1, TIOCENTERALT, TTY_ALT_HIDE_CURSOR)
#define MONITOR_LEAVE_ALT() sys_ioctl(1, TIOCLEAVEALT, 0)
#define MONITOR_WRITE_ROW(out, used) sys_write(1, out, used)
#endif

/* CPU windows are per monitor. Keep the working set within the two-page
 * user stack. ps walks the entire PID cursor regardless of display height. */
struct baseline { unsigned pid, when, ms; };
struct visible_row { struct procstat proc; int load; };
enum { VIEW_ROWS = 32, SAMPLE_ROWS = 128 };

enum { ROW_WIDTH = 96, FRAME_ROWS = VIEW_ROWS + 5 };
struct display_line { unsigned len; char text[ROW_WIDTH]; };
struct monitor_frame {
    /* Compact fingerprints avoid putting a second full frame on the small
     * applet stack. Resize/return to foreground always repaints. */
    uint64_t previous[FRAME_ROWS];
    unsigned row, old_rows, width, height;
};

static void line_text(struct display_line *line, const char *s)
{
    for (; *s && *s != '\n'; s++) {
        unsigned char c = *s;
        append_char(line->text, &line->len, sizeof line->text,
                    c >= 32 && c != 127 ? c : ' ');
    }
}

static void field(struct display_line *line, unsigned n, unsigned width)
{
    unsigned len = 1;
    for (unsigned i = n; i >= 10; i /= 10) ++len;
    while (len++ < width) line_text(line, " ");
    append_uint(line->text, &line->len, sizeof line->text, n);
}

static void draw_row(struct monitor_frame *f, struct display_line *line)
{
    if (!f) {
        put(line->text);
        put("\n");
        return;
    }
    unsigned row = f->row++;
    if (row >= f->height || row >= FRAME_ROWS) return;
    if (line->len > f->width) line->text[f->width] = 0;
    uint32_t lo = 2166136261u, hi = 5381u;
    for (const unsigned char *c = (const unsigned char *)line->text; *c; c++) {
        lo = (lo ^ *c) * 16777619u;
        hi = (hi * 33u) ^ *c;
    }
    uint64_t stamp = ((uint64_t)hi << 32) | lo;
    if (row < f->old_rows && f->previous[row] == stamp) return;
    char out[ROW_WIDTH + 16] = "";
    unsigned used = 0;
    append_text(out, &used, sizeof out, "\033[");
    append_uint(out, &used, sizeof out, row + 1);
    append_text(out, &used, sizeof out, ";1H");
    append_text(out, &used, sizeof out, line->text);
    append_text(out, &used, sizeof out, "\033[K");
    if (MONITOR_WRITE_ROW(out, used) != (int)used) success = 0;
    f->previous[row] = stamp;
}

static void draw_text(struct monitor_frame *f, const char *s)
{
    struct display_line line = {0};
    line_text(&line, s);
    draw_row(f, &line);
}

static void process_line(struct monitor_frame *f, const struct procstat *r, int load)
{
    struct display_line line = {0};
    field(&line, r->pid, 5);
    field(&line, r->ppid, 6);
    line_text(&line, " ");
    line_text(&line, r->state == PROC_STOPPED ? "T" : r->state == PROC_ZOMBIE ? "Z" :
        r->state == PROC_BLOCKED ? "S" : "R");
    if (load < 0) line_text(&line, "      -");
    else {
        field(&line, (unsigned)load/10, 5); line_text(&line, ".");
        field(&line, (unsigned)load%10, 0);
    }
    if (r->timed) field(&line, r->ms, 10); else line_text(&line, "         -");
    field(&line, r->kib, 6);
    field(&line, r->ticks, 9);
    line_text(&line, " ");
    unsigned vt = tty_vt_number(r->tty);
    if (vt) { line_text(&line, "tty"); field(&line, vt, 0); }
    else if (r->tty < 0) line_text(&line, "-");
    else if (r->tty == TTY_REMOTE) line_text(&line, "remote");
    else { line_text(&line, "pts"); field(&line, r->tty - 1, 0); }
    line_text(&line, " "); line_text(&line, r->name);
    draw_row(f, &line);
}

static void process_table(struct monitor_frame *f, unsigned height)
{
    static struct baseline samples[SAMPLE_ROWS];
    struct visible_row rows[VIEW_ROWS];
    unsigned shown = 0, cursor = 0;
    draw_text(f, "  PID  PPID S   %CPU   CPU(ms)   KiB    TICKS TTY COMMAND");
    if (height > VIEW_ROWS) height = VIEW_ROWS;
    for (;;) {
        struct procstat p;
        int rc = svc3(SYS_PROCSTAT, cursor, (uintptr_t)&p, 0);
        if (rc < 0) { fail(rc); return; }
        if (!rc) break;
        cursor = p.pid;
        if (!height) {
            if (f) break;
            process_line(0, &p, -1);
            continue;
        }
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
    for (unsigned i = 0; i < shown; ++i) process_line(f, &rows[i].proc, rows[i].load);
}

static void monitor(void)
{
    struct monitor_frame f;
    f.old_rows = f.height = f.width = 0;
    do {
        struct winsize size;
        if (sys_ioctl(1, TIOCGWINSZ, &size)) { fail(-EIO_); break; }
        int screen = MONITOR_ENTER_ALT();
        if (screen < 0) {
            if (screen == -EBUSY_) do_top();
            else fail(screen);
            break;
        }
        unsigned width = size.ws_col ? size.ws_col - 1 : 0;
        if (width >= ROW_WIDTH) width = ROW_WIDTH - 1;
        unsigned height = size.ws_row > FRAME_ROWS ? FRAME_ROWS : size.ws_row;
        if (screen || f.width != width || f.height != height) {
            f.width = width;
            f.height = height;
            f.old_rows = 0;
            put("\033[2J");
        }
        f.row = 0;
        struct display_line line = {0};
        line_text(&line, "top ");
        if (read_all("/proc/uptime", cbuf, sizeof cbuf) >= 0) line_text(&line, cbuf);
        draw_row(&f, &line);
        if (!sys_cpu()) draw_text(&f, cbuf);
        if (!svc3(SYS_RAM, (uintptr_t)cbuf, sizeof cbuf, 0)) {
            line = (struct display_line){0};
            line_text(&line, "RAM KiB (total used free) ");
            line_text(&line, cbuf + 4);
            draw_row(&f, &line);
        }
        if (!svc3(SYS_SWAP, SWAP_OP_STATUS, (uintptr_t)cbuf, sizeof cbuf))
            draw_text(&f, cbuf);
        process_table(&f, height > f.row + 1 ? height - f.row - 1 : 0);
        unsigned visible = f.row < height ? f.row : height;
        while (f.row < f.old_rows) draw_text(&f, "");
        f.old_rows = visible;
        if (!success) break;
        int key;
        do {
            key = svc3(SYS_IOCTL, 1, TIOCALTWAIT, 1000);
            if (key == 'q' + 1 || key == 'Q' + 1) goto done;
        } while (key > 0);
        if (key < 0 && key != -EINTR_) break;
    } while (success);
done:
    MONITOR_LEAVE_ALT();
}
