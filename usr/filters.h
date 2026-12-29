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

/* FAT position syscalls currently expose nonnegative signed 32-bit offsets.
 * Limit RAM instead of line length: scan in chunks, seek and emit matches. */
/* A backward FAT seek can restart cluster traversal. If the suffix
 * is large or has few newlines, switch to linear passes instead. */
static int tail_find_forward(int fd, int origin, int end, unsigned count)
{
    char block[256];
    unsigned breaks = 0, skip = 0;
    for (int pass = 0; pass < 2; ++pass) {
        int rc = sys_lseek(fd, origin, SEEK_SET_);
        if (rc < 0) return rc;
        for (int at = origin; at < end;) {
            unsigned size = (unsigned)(end - at);
            if (size > sizeof block) size = sizeof block;
            int n = sys_read(fd, block, size);
            if (n <= 0) return n ? n : -EIO_;
            for (int i = 0; i < n; ++i)
                if (block[i] == '\n' && at + i + 1 != end) {
                    if (!pass) ++breaks;
                    else if (!--skip) return at + i + 1;
                }
            at += n;
        }
        if (breaks < count) return origin;
        skip = breaks - count + 1;
    }
    return -EIO_;
}

static int file_tail(int fd, unsigned count)
{
    if (!count) return 0;
    int origin = sys_lseek(fd, 0, SEEK_CUR_);
    if (origin < 0) return origin;
    int end = sys_lseek(fd, 0, SEEK_END_);
    if (end < 0) return end;
    char block[256];
    int high = end, first = origin, rc;
    unsigned requested = count;
    while (high > origin) {
        if (end - high >= 32 * 1024) {
            first = tail_find_forward(fd, origin, end, requested);
            if (first < 0) return first;
            break;
        }
        int low = high - origin > (int)sizeof block ? high - (int)sizeof block : origin;
        rc = sys_lseek(fd, low, SEEK_SET_);
        if (rc < 0) return rc;
        int n = sys_read(fd, block, high - low);
        if (n != high - low) return n < 0 ? n : -EIO_;
        for (int i = n; i-- > 0;) {
            /* A final newline terminates the last line; it does not add one. */
            if (block[i] == '\n' && low + i + 1 != end && !--count) {
                first = low + i + 1;
                goto emit;
            }
        }
        high = low;
    }
emit:
    rc = sys_lseek(fd, first, SEEK_SET_);
    return rc < 0 ? rc : stream_copy(fd);
}

static int emit_file_range(int fd, unsigned first, unsigned limit)
{
    int rc = sys_lseek(fd, first, SEEK_SET_);
    if (rc < 0) return rc;
    char block[256];
    while (first < limit) {
        unsigned n = limit - first;
        if (n > sizeof block) n = sizeof block;
        rc = sys_read(fd, block, n);
        if (rc <= 0) return rc ? rc : -EIO_;
        first += (unsigned)rc;
        rc = write_bytes(block, rc);
        if (rc) return rc;
    }
    return 0;
}

static int file_grep(int fd, const char *pattern)
{
    unsigned m = text_len(pattern);
    uint16_t restart[PROC_PATH];
    if (m >= sizeof restart / sizeof *restart) return -E2BIG_;
    if (m) restart[0] = 0;
    for (unsigned i = 1, p = 0; i < m; ++i) {
        while (p && pattern[p] != pattern[i]) p = restart[p - 1];
        if (pattern[p] == pattern[i]) ++p;
        restart[i] = p;
    }

    int initial = sys_lseek(fd, 0, SEEK_CUR_);
    if (initial < 0) return initial;
    unsigned base = (unsigned)initial, line = base, partial = 0;
    int found = 0, matched = !m;
    char block[256];
    for (;;) {
        int n = sys_read(fd, block, sizeof block);
        if (n < 0) return n;
        if (!n) break;
        if ((unsigned)n > 0x7fffffffu - base) return -E2BIG_;
        unsigned next = base + (unsigned)n;
        for (int i = 0; i < n; ++i) {
            char c = block[i];
            if (c != '\n') {
                if (!matched) {
                    while (partial && c != pattern[partial]) partial = restart[partial - 1];
                    if (c == pattern[partial]) ++partial;
                    matched = partial == m;
                }
                continue;
            }
            unsigned end = base + (unsigned)i + 1;
            if (matched) {
                found = 1;
                int rc;
                if (line >= base) {
                    rc = write_bytes(block + (line - base), end - line);
                } else {
                    rc = emit_file_range(fd, line, end);
                    if (!rc) {
                        int pos = sys_lseek(fd, next, SEEK_SET_);
                        if (pos < 0) rc = pos;
                    }
                }
                if (rc) return rc;
            }
            line = end;
            matched = !m;
            partial = 0;
        }
        base = next;
    }

    if (base > line && matched) return emit_file_range(fd, line, base);
    if (!found) success = 0;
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
#ifdef PIOS_NOR_BOOT
    if (app!=APP_grep && app!=APP_wc) { fail(-ENOENT_); return; }
#endif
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
    int type = svc3(SYS_FDTYPE, fd, 0, 0);
    int rc = type == FD_FAT && app == APP_tail ? file_tail(fd, count) :
             type == FD_FAT && app == APP_grep ? file_grep(fd, pattern) :
             filter(fd, app, count, pattern, mode);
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
