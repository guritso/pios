#include "pios.h"
#include "pios/proc.h"
#include "pios/service.h"
#include <stdio.h>
#include <string.h>

static struct service *services;

static const char *describe(struct service *s)
{
    static const char *const names[] = {"inactive", "starting", "active", "stopping"};
    if (s->failed)
        return "failed";
    if (s->request == SERVICE_RESTART)
        return "restarting";
    if (s->request == SERVICE_START)
        return "starting";
    if (s->request == SERVICE_STOP)
        return "stopping";
    return names[s->state()];
}

static void enqueue(struct service *s, unsigned op)
{
    s->failed = 0;
    s->request = op;
    s->since = uptime_ms;
}

int service_list_at(unsigned ordinal, char *out)
{
    struct service *s = services;
    while (s && ordinal) {
        s = s->next;
        ordinal--;
    }
    if (!s) return 0;
    int len = snprintf(out, MSG, "%s %s", s->name, describe(s));
    return len < 0 || len >= MSG ? -E2BIG_ : 1;
}

int service_request(const char *name, unsigned op, char *out)
{
    if (!services)
        return -ENODEV_;
    if (op == SERVICE_LIST) {
        unsigned n = 0;
        for (struct service *s = services; s; s = s->next) {
            int len = snprintf(out + n, MSG - n, "%s%s %s", n ? "\n" : "", s->name,
                               describe(s));
            if (len < 0 || (unsigned)len >= MSG - n)
                return -EINVAL_;
            n += len;
        }
        return 0;
    }
    for (struct service *s = services; s; s = s->next) {
        if (strcmp(name, s->name))
            continue;
        if (op == SERVICE_STATUS) {
            if (s->detail && !s->request && !s->failed)
                s->detail(out);
            else
                snprintf(out, MSG, "%s %s", s->name, describe(s));
            return 0;
        }
        if (op != SERVICE_START && op != SERVICE_STOP && op != SERVICE_RESTART)
            return -EINVAL_;
        if (s->request)
            return -EBUSY_;
        enqueue(s, op);
        snprintf(out, MSG, "%s %s", s->name, describe(s));
        return 0;
    }
    return -ENOENT_;
}

static void advance(struct service *s)
{
    if (uptime_ms - s->since >= 15000)
        goto failed;
    enum service_state state = s->state();
    if (state == SERVICE_STARTING || state == SERVICE_STOPPING)
        return;
    if (s->request == SERVICE_RESTART && state == SERVICE_OFF)
        s->request = SERVICE_START;
    int on = s->request == SERVICE_START;
    if (state != (on ? SERVICE_ON : SERVICE_OFF)) {
        if (!s->power(on))
            goto failed;
        if (s->request == SERVICE_RESTART) {
            s->request = SERVICE_START;
            return;
        }
        if (s->state() != (on ? SERVICE_ON : SERVICE_OFF))
            return;
    }
    s->request = 0;
    klog("service", s->name, describe(s));
    if (s->boot_start) {
        s->boot_start = 0;
        console_boot_result(0, on ? "Started" : "Stopped", s->name);
    }
    return;
failed:
    s->request = 0;
    s->failed = 1;
    klog("service", s->name, "failed");
    if (s->boot_start) {
        s->boot_start = 0;
        console_boot_result(-1, "Start", s->name);
    }
}

void services_poll(void)
{
    if (!services)
        return;
    for (struct service *s = services; s; s = s->next) {
        if (s->request)
            advance(s);
        if (s->poll && s->state() == SERVICE_ON)
            s->poll(online);
    }
}

/* Register statically allocated drivers during initialization only. */
void service_register(struct service *s)
{
    struct service **tail = &services;
    while (*tail) {
        if (!strcmp((*tail)->name, s->name))
            return;
        tail = &(*tail)->next;
    }
    *tail = s;
    enqueue(s, SERVICE_START);
    s->boot_start = console_boot_active();
    if (s->boot_start) console_boot_status(1, "Starting", s->name);
}
