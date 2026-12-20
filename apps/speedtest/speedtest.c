#define CLI_VERSION "1.2.0"
#include "cli.h"
#include "pios/bin.h"
PIOS_PACKAGE_VERSION(CLI_VERSION);

enum { BATCH = 3, ROUNDS = 4, PAYLOAD = 80 };

static int clock_ms(unsigned *out)
{
    char buf[24];
    int fd = sys_open("/proc/uptime", O_RDONLY);
    if (fd < 0) return fd;
    int n = sys_read(fd, buf, sizeof buf);
    sys_close(fd);
    unsigned value = 0;
    int i = 0;
    while (i < n && buf[i] >= '0' && buf[i] <= '9')
        value = value * 10 + (unsigned)(buf[i++] - '0');
    if (!i || i == n || buf[i] != ' ') return -EIO_;
    *out = value;
    return 0;
}

static void pattern(char *s, unsigned index)
{
    for (unsigned j = 0; j < PAYLOAD; j++)
        s[j] = 'a' + (index + j) % 26;
    s[PAYLOAD] = 0;
}

static int run(int echo)
{
    char reply[OUT_CAP], ids[BATCH][9], data[PAYLOAD+1], first[OUT_CAP];
    unsigned start, end, bytes = 0;
    int rc = clock_ms(&start);
    if (rc < 0) return rc;
    if (!echo) {
        /* Signed catalogs are cached. Time the actual fetch and verification.
         * Development builds reject sync and still provide remote listings. */
        rc = sys_net(NET_OP_PKG_SYNC, "", reply, sizeof reply);
        if (!rc) {
            if (text_len(reply) != 15) return -EIO_;
            copy_str(ids[0], reply + 7);
            rc = sys_net(NET_OP_WAIT, ids[0], reply, sizeof reply);
            if (rc < 0) return rc;
            if (!str_eq(reply, "catalog synchronized")) {
                put(reply);
                return 1;
            }
            rc = clock_ms(&end);
            if (rc < 0) return rc;
            put("Index sync + verify\n");
            put_uint(end - start);
            put(" ms");
            return 0;
        }
        if (rc != -EINVAL_) return rc;
    }
    for (unsigned round = 0; round < ROUNDS; round++) {
        for (unsigned j = 0; j < BATCH; j++) {
            pattern(data, round * BATCH + j);
            rc = sys_net(echo ? NET_OP_ECHO : NET_OP_PKG_LIST,
                         echo ? data : "", reply, sizeof reply);
            if (rc < 0) return rc;
            if (text_len(reply) != 15) return -EIO_;
            copy_str(ids[j], reply + 7);
        }
        for (unsigned j = 0; j < BATCH; j++) {
            rc = sys_net(NET_OP_WAIT, ids[j], reply, sizeof reply);
            if (rc < 0) return rc;
            if (echo) {
                pattern(data, round * BATCH + j);
                if (!str_eq(reply, data)) return -EIO_;
            } else {
                if (reply[0] < 'a' || reply[0] > 'z') {
                    put(reply);
                    return 1;
                }
                if (!bytes) copy_str(first, reply);
                if (!str_eq(reply, first)) {
                    put("Catalog changed");
                    return 1;
                }
            }
            bytes += text_len(reply);
        }
    }
    rc = clock_ms(&end);
    if (rc < 0) return rc;
    unsigned ms = end - start;
    if (!ms) return -ENODATA_;
    put(echo ? "Echo (each direction)" : "Catalog RX");
    put("\n"); put_uint(BATCH * ROUNDS); put(" replies, "); put_uint(bytes);
    put(" B\n"); put_uint(ms); put(" ms\n"); put_uint(bytes * 1000 / ms);
    put(" B/s");
    return 0;
}

static int download(void)
{
    char reply[OUT_CAP], id[9];
    unsigned start, end;
    int rc = clock_ms(&start);
    if (rc < 0) return rc;
    rc = sys_net(NET_OP_PKG_INSTALL, "linkdata", reply, sizeof reply);
    if (rc == -EEXIST_)
        rc = sys_net(NET_OP_PKG_UPDATE, "linkdata", reply, sizeof reply);
    if (rc < 0) return rc;
    if (text_len(reply) != 15) return -EIO_;
    copy_str(id, reply + 7);
    rc = sys_net(NET_OP_WAIT, id, reply, sizeof reply);
    if (rc < 0) return rc;
    rc = clock_ms(&end);
    if (rc < 0) return rc;
    if (!str_eq(reply, "installed /bin/linkdata") && !str_eq(reply, "updated /bin/linkdata")) {
        put(reply);
        return 1;
    }
    int fd = sys_open("/bin/linkdata", O_RDONLY);
    if (fd < 0) return fd;
    int bytes = sys_lseek(fd, 0, SEEK_END_);
    sys_close(fd);
    if (bytes != 32768) return -EIO_;
    unsigned ms = end - start;
    if (!ms) return -ENODATA_;
    put("Download 100% (32 KiB)\n");
    put_uint(ms); put(" ms\n"); put_uint((unsigned)bytes * 1000 / ms);
    put(" B/s incl. install");
    return 0;
}

static int starts_with(const char *s, const char *p)
{
    while (*p)
        if (*s++ != *p++) return 0;
    return 1;
}

static int http_speedtest(const char *url)
{
    char reply[OUT_CAP], id[9];
    int rc = sys_net(NET_OP_SPEEDTEST, url, reply, sizeof reply);
    if (rc == -ENOSYS_) {
        put("HTTP speedtest requires PAN");
        return 1;
    }
    if (rc < 0) return rc;
    if (text_len(reply) != 15) return -EIO_;
    copy_str(id, reply + 7);
    char previous[OUT_CAP] = {0};
    const char pending[] = "pending\n";
    if (!svc3(SYS_ISATTY, 1, 0, 0)) {
        rc = sys_net(NET_OP_WAIT, id, reply, sizeof reply);
    } else for (;;) {
        rc = sys_net(NET_OP_SPEEDTEST_STATUS, id, reply, sizeof reply);
        if (rc == -EINVAL_ || rc == -ENOSYS_) {
            put("Live progress needs a newer PAN build.\n");
            rc = sys_net(NET_OP_WAIT, id, reply, sizeof reply);
            break;
        }
        if (rc < 0 || !starts_with(reply, pending)) break;
        char *line = reply + sizeof pending - 1;
        for (char *p = line; *p; ++p)
            if (*p == '\n') *p = ' ';
        if (!str_eq(line, previous)) {
            copy_str(previous, line);
            unsigned n = text_len(line);
            line[n++] = '\n';
            int written = sys_write(1, line, n);
            if (written < 0) return written;
        }
        rc = svc3(SYS_SLEEP_MS, 500, 0, 0);
        if (rc < 0) return rc;
    }
    if (rc < 0) return rc;
    put(reply);
    return starts_with(reply, "HTTP 200 ") ? 0 : 1;
}

__attribute__((noreturn)) void _start(int argc, char **argv)
{
    if (argc == 2 && cli_info("speedtest", argv[1], "speedtest [download]\n  speedtest catalog\n  speedtest echo\n  speedtest http://URL\nMeasure transfers.", 1))
        sys_exit(0);
    int rc;
    if (argc == 1 || (argc == 2 && str_eq(argv[1], "download")))
        rc = download();
    else if (argc == 2 && str_eq(argv[1], "catalog"))
        rc = run(0);
    else if (argc == 2 && str_eq(argv[1], "echo")) {
        rc = run(1);
        if (rc == -EINVAL_) {
            put("Echo unavailable\nUse speedtest catalog");
            sys_exit(1);
        }
    } else if (argc == 2 && (starts_with(argv[1], "http://") || starts_with(argv[1], "https://"))) {
        rc = http_speedtest(argv[1]);
    } else {
        put("speedtest [download|catalog|echo|http://URL]");
        sys_exit(1);
    }
    if (rc < 0) put_err(rc);
    sys_exit(rc != 0);
}
