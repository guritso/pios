/* The ARM shell owns its line editor. Children inherit the saved tty mode. */
enum { HIST = 16 };
static char history[HIST][LINE_CAP];
static unsigned history_count, next_history;

static void move_cursor(unsigned n, char dir)
{
    if (!n) return;
    put("\033[");
    put_uint(n);
    sys_write(1, &dir, 1);
}

static void complete_word(unsigned *used)
{
    unsigned first = *used, base;
    while (first && line[first - 1] != ' ' && line[first - 1] != '|') first--;
    base = first;
    for (unsigned i = first; i < *used; ++i)
        if (line[i] == '/') base = i + 1;
    char dir[LINE_CAP], name[PROC_PATH], match[PROC_PATH];
    unsigned n = base - first;
    for (unsigned i = 0; i < n; i++) dir[i] = line[first+i];
    dir[n] = 0;
    int fd = sys_open(n ? dir : first ? "." : "/bin", O_RDONLY | O_DIRECTORY);
    if (fd < 0) return;
    int kind, last = 0;
    unsigned matches = 0, common = 0, prefix = *used - base;
    while ((kind = sys_getdents(fd, name, sizeof name)) > 0) {
        unsigned i = 0;
        while (i < prefix && name[i] && line[base+i] == name[i]) ++i;
        if (i != prefix) continue;
        if (!matches++) {
            copy_str(match, name);
            common = text_len(name);
            last = kind;
        } else {
            while (i < common && name[i] == match[i]) ++i;
            common = i;
        }
    }
    sys_close(fd);
    if (!matches || base + common + 1 >= LINE_CAP) return;
    for (unsigned i = prefix; i < common; ++i) line[(*used)++] = match[i];
    if (matches == 1) line[(*used)++] = last == 2 ? '/' : ' ';
    line[*used] = 0;
}

static int read_command(char *buf)
{
    return svc3(SYS_READCMD, 0, (uintptr_t)buf, 1);
}

static int edit_command(void)
{
    struct termios saved;
    char draft[LINE_CAP], cwd[PROC_PATH];
    unsigned used = 0, pos = 0, depth = 0, esc = 0;
    if (tcgetattr(0, &saved)) return -1;
    struct termios edit = saved;
    int editing = (saved.c_lflag & (ICANON | ECHO)) == (ICANON | ECHO);
    if (editing) {
        edit.c_lflag &= ~(ICANON | ECHO);
        edit.c_cc[VMIN] = 1;
        if (tcsetattr(0, TCSETS, &edit)) return -1;
    }
    put("vita:");
    if (sys_getcwd(cwd, sizeof cwd) >= 0) put(cwd);
    put("$ ");
    line[0] = 0;
    int rc;
    for (;;) {
        char c;
        rc = read_command(&c);
        if (rc != 1) { used = 0; break; }
        if (c == '\n' || c == '\r') {
            if (editing) put("\n");
            break;
        }
        if (!editing) {
            if (used + 1 < LINE_CAP && c) line[used++] = c;
            continue;
        }
        unsigned old = pos;
        if (esc) {
            if (esc == 1 && c == '[') { esc = 2; continue; }
            if (esc == 2 && c == '3') { esc = 3; continue; }
            c = esc == 3 ? 4 : c == 'A' ? 16 : c == 'B' ? 14 :
                c == 'C' ? 6 : c == 'D' ? 2 : c == 'H' ? 1 : c == 'F' ? 5 : 0;
            esc = 0;
        }
        if (c == 27) { esc = 1; continue; }
        if (c == 1 || c == 5 || c == 2 || c == 6) {
            if (c == 1) pos = 0;
            if (c == 5) pos = used;
            if (c == 2 && pos) pos--;
            if (c == 6 && pos < used) pos++;
            move_cursor(old > pos ? old-pos : pos-old, old > pos ? 'D' : 'C');
            continue;
        }
        if (c == 16 || c == 14) {
            if (c == 16 && depth < history_count) {
                if (!depth) copy_str(draft, line);
                ++depth;
            } else if (c == 14 && depth) --depth;
            else continue;
            copy_str(line, depth ? history[(next_history + HIST - depth)%HIST] : draft);
            used = pos = text_len(line);
        } else if (c == 9 && pos == used) {
            complete_word(&used);
            pos = used;
        } else if (c == 4 || c == 8 || c == 127) {
            if (c == 4 && !used) { rc = 0; break; }
            if (c != 4) { if (!pos) continue; pos--; }
            if (pos == used) continue;
            for (unsigned i = pos; i < used; ++i) line[i] = line[i+1];
            used--;
        } else if (c == 21) {
            for (unsigned i = pos; i <= used; i++) line[i-pos] = line[i];
            used -= pos;
            pos = 0;
        } else if (c == 11) {
            used = pos;
            line[used] = 0;
        } else if (c >= 32 && c <= 126 && used + 1 < LINE_CAP) {
            for (unsigned i = used; i > pos; --i) line[i] = line[i-1];
            line[pos++] = c;
            line[++used] = 0;
            if (pos == used) { sys_write(1, &c, 1); continue; }
        } else continue;
        move_cursor(old, 'D');
        put(line);
        put("\033[K");
        move_cursor(used - pos, 'D');
    }
    if (editing) tcsetattr(0, TCSETS, &saved);
    line[used] = 0;
    if (!rc) return -1;
    if (rc == -EINTR_ && editing) put("^C\n");
    if (used && editing) {
        copy_str(history[next_history], line);
        next_history = (next_history+1)%HIST;
        if (history_count < HIST) history_count++;
    }
    return used;
}
