/* Small stream filters for the ARM multicall binary. */
static int write_bytes(const char *s, unsigned n)
{
    while (n) {
        int rc = sys_write(1, s, n);
        if (rc <= 0) return rc ? rc : -EIO_;
        s += rc;
        n -= rc;
    }
    return 0;
}

static int stream_copy(int fd)
{
    char data[256];
    for (;;) {
        int n = sys_read(fd, data, sizeof data);
        if (n <= 0) return n;
        int rc = write_bytes(data, n);
        if (rc) return rc;
    }
}

static int contains(const char *s, unsigned len, const char *needle)
{
    unsigned m = text_len(needle);
    for (unsigned i = 0; i + m <= len; ++i) {
        unsigned j = 0;
        while (j < m && s[i+j] == needle[j]) j++;
        if (j == m) return 1;
    }
    return 0;
}

static int filter(int fd, enum applet app, unsigned count, const char *pattern, char mode)
{
    char data[256], ring[4096];
    unsigned start = 0, used = 0, lines = 0, words = 0, bytes = 0;
    int word = 0, found = 0;
    if (!count && (app == APP_head || app == APP_tail)) return 0;
    for (;;) {
        int n = sys_read(fd, data, sizeof data);
        if (n < 0) return n;
        if (!n) break;
        bytes += n;
        for (int i = 0; i < n; i++) {
            char c = data[i];
            if (app == APP_wc) {
                int space = c == ' ' || (c >= 9 && c <= 13);
                if (!space && !word) words++;
                word = !space;
                if (c == '\n') lines++;
            } else if (app == APP_head) {
                if (c == '\n' && ++lines == count) return write_bytes(data, i + 1);
            } else if (app == APP_grep) {
                if (used == sizeof ring) return -E2BIG_;
                ring[used++] = c;
                if (c != '\n') continue;
                if (contains(ring, used-1, pattern)) {
                    found = 1;
                    int rc = write_bytes(ring, used);
                    if (rc) return rc;
                }
                used = 0;
            } else {
                if (lines == count) {
                    while (used) {
                        char old = ring[start];
                        start = (start + 1) % sizeof ring;
                        used--;
                        if (old == '\n') break;
                    }
                    lines--;
                }
                if (used == sizeof ring) return -E2BIG_;
                ring[(start+used++) % sizeof ring] = c;
                if (c == '\n') lines++;
            }
        }
        if (app == APP_head) {
            int rc = write_bytes(data, n);
            if (rc) return rc;
        }
    }
    if (app == APP_grep) {
        if (used && contains(ring, used, pattern)) return write_bytes(ring, used);
        if (!found) success = 0;
    } else if (app == APP_tail) {
        unsigned first = sizeof ring - start;
        if (first > used) first = used;
        int rc = write_bytes(ring + start, first);
        return rc ? rc : write_bytes(ring, used - first);
    } else if (app == APP_wc) {
        if (!mode || mode == 'l') put_uint(lines);
        if (!mode) put(" ");
        if (!mode || mode == 'w') put_uint(words);
        if (!mode) put(" ");
        if (!mode || mode == 'c') put_uint(bytes);
        put("\n");
    }
    return 0;
}

static void cmd_filter(enum applet app, int argc, char **argv)
{
    unsigned count = 10;
    char mode = 0;
    const char *pattern = "";
    int i = 1;
    if (app == APP_grep) {
        if (i < argc && str_eq(argv[i], "-F")) i++;
        if (i == argc) { fail(-EINVAL_); return; }
        pattern = argv[i++];
    } else if (i < argc && argv[i][0] == '-' && argv[i][1]) {
        const char *option = argv[i++] + 1;
        if (app == APP_wc) {
            mode = *option;
            if (option[1] || (mode != 'l' && mode != 'w' && mode != 'c')) {
                fail(-EINVAL_); return;
            }
        } else {
            if (str_eq(option, "n")) option = i < argc ? argv[i++] : "";
            if (!*option || !parse_u32(option, &count)) { fail(-EINVAL_); return; }
        }
    }
    if (argc - i > 1) { fail(-EINVAL_); return; }
    int fd = i == argc || str_eq(argv[i], "-") ? 0 : sys_open(argv[i], O_RDONLY);
    if (fd < 0) { fail(fd); return; }
    int rc = filter(fd, app, count, pattern, mode);
    if (fd) sys_close(fd);
    if (rc) fail(rc);
}

static void cmd_stty(int argc, char **argv)
{
    struct termios t;
    int rc = tcgetattr(0, &t);
    if (rc < 0) { fail(rc); return; }
    if (argc == 1) {
        put(t.c_lflag & ICANON ? "icanon" : "-icanon");
        put(t.c_lflag & ECHO ? " echo" : " -echo");
        put(t.c_lflag & ISIG ? " isig" : " -isig");
        return;
    }
    for (int i = 1; i < argc; i++) {
        const char *s = argv[i];
        if (str_eq(s, "size") && argc == 2) {
            struct winsize w;
            rc = sys_ioctl(0, TIOCGWINSZ, &w);
            if (rc < 0) fail(rc);
            else { put_uint(w.ws_row); put(" "); put_uint(w.ws_col); }
            return;
        }
        if (str_eq(s, "raw")) {
            t.c_lflag = t.c_iflag = t.c_oflag = 0;
            t.c_cc[VMIN] = 1;
        } else if (str_eq(s, "sane")) {
            t.c_lflag = ICANON | ECHO | ISIG;
            t.c_iflag = ICRNL;
            t.c_oflag = OPOST | ONLCR;
        } else {
            int clear = *s == '-';
            s += clear;
            unsigned flag = str_eq(s,"echo") ? ECHO : str_eq(s,"icanon") ? ICANON :
                            str_eq(s,"isig") ? ISIG : 0;
            if (!flag) { fail(-EINVAL_); return; }
            if (clear) t.c_lflag &= ~flag;
            else t.c_lflag |= flag;
        }
    }
    rc = tcsetattr(0, TCSETS, &t);
    if (rc) fail(rc);
}
