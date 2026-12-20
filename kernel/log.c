#include <stdio.h>
#include <string.h>
#include "pios.h"
#include "pios/proc.h"

/* Cooperative, bounded and allocation-free. Only constant event names and
 * validated status codes belong here, never argv, filenames or payloads. */
enum { RECORDS = 64, WIDTH = 88 };
static char records[RECORDS][WIDTH];
static unsigned head, used, next_record;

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
    snprintf(line, sizeof line, "%u %s %s %s", uptime_ms, source, event, status);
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
