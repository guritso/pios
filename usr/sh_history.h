/* Each interactive shell appends only its own submitted lines. FatFs
 * FF_FS_LOCK excludes other writers throughout seek, trim and close. */
enum { HISTORY_FILE_MAX = 32768, HISTORY_TAIL = HIST_BYTES + SHELL_LINE_CAP };

static int history_open(int flags)
{
    /* Do not trust an inherited HOME for writes from a privileged shell. */
    int uid = sys_getuid();
    if (uid < 0 || uid != sys_geteuid()) return -1;
    char path[48] = "/root/.sh_history";
    if (uid) {
        char digits[10];
        unsigned n = 0, id = (unsigned)uid;
        do { digits[n++] = '0' + id % 10; id /= 10; } while (id);
        copy_str(path, "/home/");
        unsigned end = 6;
        while (n) path[end++] = digits[--n];
        copy_str(path + end, "/.sh_history");
    }
    for (unsigned attempt = 0;; attempt++) {
        int fd = sys_open(path, flags | FD_CLOEXEC);
        if (fd != -EAGAIN_ || attempt == 5) return fd;
        svc3(SYS_SLEEP_MS, 10, 0, 0);
    }
}

static void history_load(int local)
{
    int fd = history_open(O_RDONLY);
    if (fd < 0) return;
    int size = sys_lseek(fd, 0, SEEK_END_);
    int start = size > HISTORY_TAIL ? size - HISTORY_TAIL : 0;
    if (size > 0 && sys_lseek(fd, start, SEEK_SET_) == start) {
        char block[256];
        unsigned used = 0;
        int skip = start != 0, n;
        while ((n = sys_read(fd, block, sizeof block)) > 0) {
            for (int i = 0; i < n; i++) {
                unsigned char c = block[i];
                if (c == '\n') {
                    if (!skip && used && line[0] != ' ') {
                        line[used] = 0;
                        if (local) {
                            if (used < LINE_CAP) sys_ioctl(0, TIOCADDHISTORY, line);
                        } else remember_line(used + 1);
                    }
                    used = skip = 0;
                } else if (c < 32 || c > 126 || used + 1 >= sizeof line) skip = 1;
                else if (!skip) line[used++] = c;
            }
        }
    }
    line[0] = 0;
    sys_close(fd);
}

/* On rollover, retain whole records from the shared on-disk tail, never
 * the caller's stale private history. Source and destination do not overlap. */
static int history_trim(int fd, int size)
{
    char block[256];
    int from = size - HISTORY_TAIL, to = 0, skip = 1;
    while (from < size) {
        if (sys_lseek(fd, from, SEEK_SET_) != from) return -1;
        int n = sys_read(fd, block, sizeof block);
        if (n <= 0) return -1;
        from += n;
        int first = 0;
        while (skip && first < n) skip = block[first++] != '\n';
        if (first == n) continue;
        if (sys_lseek(fd, to, SEEK_SET_) != to ||
            sys_write(fd, block + first, n - first) != n - first) return -1;
        to += n - first;
    }
    if (svc3(SYS_FTRUNCATE, fd, to, 0)) return -1;
    return sys_lseek(fd, to, SEEK_SET_);
}

static void history_save(unsigned used)
{
    if (!used || used >= sizeof line || line[0] == ' ') return;
    for (unsigned i = 0; i < used; i++)
        if (line[i] < 32 || line[i] > 126) return;
    int fd = history_open(O_RDWR | O_CREAT);
    if (fd < 0) return;
    int size = sys_lseek(fd, 0, SEEK_END_);
    if (size >= 0) {
        /* Also recovers a file that was edited or copied in above the cap. */
        if ((unsigned)size + used + 1 > HISTORY_FILE_MAX) size = history_trim(fd, size);
        /* Never join an interrupted last record to a new command. Discard
           the incomplete suffix before appending a full line. */
        if (size > 0) {
            char buf[SHELL_LINE_CAP];
            int pos = size, n = size < SHELL_LINE_CAP ? size : SHELL_LINE_CAP;
            if (sys_lseek(fd, size-n, SEEK_SET_) != size-n || sys_read(fd,buf,n) != n)
                goto done;
            while (n && buf[n-1] != '\n') { n--; pos--; }
            if ((!n && pos) || sys_lseek(fd,pos,SEEK_SET_) != pos) goto done;
            if (size != pos && svc3(SYS_FTRUNCATE,fd,pos,0)) goto done;
            size = pos;
            /* Skip a repeat of the last record, as bash does with ignoredups. */
            int at = n - 1 - (int)used;
            if (at > 0 ? buf[at-1] == '\n' : !at && n == pos) {
                unsigned i = 0;
                while (i < used && buf[at+i] == line[i]) i++;
                if (i == used) goto done;
            }
        }
        if (size >= 0) {
            line[used] = '\n';
            if (sys_write(fd,line,used+1) != (int)used+1)
                svc3(SYS_FTRUNCATE,fd,size,0);
            line[used] = 0;
        }
    }
done:
    sys_close(fd);
}
