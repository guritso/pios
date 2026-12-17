#include <stdio.h>
#include <string.h>
#include "pios.h"

/* Cooperative, bounded and allocation-free. Only constant event names and
 * validated status codes belong here, never argv, filenames or payloads. */
enum { RECORDS = 64, WIDTH = 88 };
static char records[RECORDS][WIDTH];
static unsigned head, used;

__attribute__((used, noinline)) void log_commit(const char *line)
{
    strcpy(records[head], line);
    head = (head + 1) % RECORDS;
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
    unsigned size = 0;
    for (; skip < used; skip++) {
        const char *line = records[(head + RECORDS - 1 - skip) % RECORDS];
        if (size + strlen(line) + 16 >= MSG) {
            sprintf(out + size, "[dmesg %u]", skip);
            return;
        }
        size += sprintf(out + size, "%s\n", line);
    }
    out[size - 1] = 0;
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
