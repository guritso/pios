#ifdef PIOS_PAN
#include "pan.h"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pios/net.h"
#include "pios/bin.h"
#include "pios/pkg.h"
#include "pios/storage.h"

/* A fixed quota for each live process keeps a slow peer or a busy terminal
 * from consuming the other processes' mailboxes. Only a process's own
 * completed slots may be recycled on its next submission. */
enum { PER_PID = 3, NAME = 86, BODY = 96 };
enum state { QUEUED, SENT, DONE };
struct request {
    struct request *next;
    uint32_t id, since, progress;
    int pid;
    uint8_t notify_local, op, state, gateway;
    union {
        char name[NAME];
        char body[BODY + 1];
    } value;
};
static struct request *requests;
static uint32_t sequence;

static int package_op(unsigned op)
{
    return op == NET_OP_PKG_SYNC || op == NET_OP_PKG_INSTALL || op == NET_OP_PKG_UPDATE;
}
static const char *package_name(const struct request *r)
{
    if (r->op == NET_OP_PKG_SYNC) return "";
    return r->value.name + (r->op == NET_OP_PKG_UPDATE ?
                            sizeof "pkg:update:" - 1 : sizeof "pkg:install:" - 1);
}
static int active(const struct request *r)
{
    return r->state == QUEUED || r->state == SENT;
}
static uint32_t ticket(const char *s)
{
    uint32_t n = 0;
    if (!s || strlen(s) != NET_TICKET)
        return 0;
    for (unsigned i = 0; i < NET_TICKET; i++) {
        unsigned char c = s[i];
        if (c >= '0' && c <= '9')
            n = n * 16 + c - '0';
        else if (c >= 'a' && c <= 'f')
            n = n * 16 + c - 'a' + 10;
        else
            return 0;
    }
    return n;
}
static struct request *find(uint32_t id)
{
    for (struct request *r = requests; id && r; r = r->next)
        if (r->id == id) return r;
    return NULL;
}
int net_ticket_pending(const char *s)
{
    struct request *r = find(ticket(s));
    return r && active(r);
}
void net_foreground_status(int pid, const char *id, char *out)
{
    strcpy(out, TTY_JOB_PENDING);
    struct request *r = find(ticket(id));
    if (!r || r->pid != pid || !active(r) || !package_op(r->op))
        return;
    unsigned done, total;
    const char *name = r->op == NET_OP_PKG_SYNC ? "index" : package_name(r);
    if (pkg_progress(r->id, &done, &total)) {
        snprintf(out, MSG, TTY_JOB_PROGRESS "Download %s\n%u/%u B (%u%%)",
                 name, done, total, total < 42949673u ? done * 100 / total : done / (total / 100));
    } else
        snprintf(out, MSG, TTY_JOB_PROGRESS "Waiting for %s", name);
}

static void finish(struct request *r, const char *text, int notify)
{
    if (package_op(r->op))
        pkg_discard(r->id);
    r->state = DONE;
    snprintf(r->value.body, sizeof r->value.body, "%s", text);
#ifdef __arm__
    proc_net_wake(r->pid);
#endif
    if (notify && r->notify_local)
        output(r->value.body);
}
void net_tick(void)
{
    for (struct request *r = requests; r; r = r->next) {
        int expired = package_op(r->op)
                          ? uptime_ms - r->since >= 900000u ||
                                (r->state == SENT && uptime_ms - r->progress >= 30000u)
                          : uptime_ms - r->since >= 30000u;
        if (active(r) && expired) {
            finish(r, "ETIMEDOUT", 1);
            klog("net", "request", "ETIMEDOUT");
        }
    }
}
void net_offline(void)
{
    for (struct request *r = requests; r; r = r->next)
        if (active(r)) finish(r, "ENETDOWN", 1);
}
void net_drop(int pid)
{
    struct request **link = &requests;
    while (*link) {
        struct request *r = *link;
        if (pid && r->pid != pid) {
            link = &r->next;
            continue;
        }
        if (package_op(r->op)) pkg_discard(r->id);
        *link = r->next;
        free(r);
    }
    /* Keep the sequence across process and scheduler resets in this boot. */
}
void net_info(char *out)
{
#ifdef PIOS_PAN
    pan_info(out);
    return;
#endif
#ifdef __arm__
    if (direct_login()) {
        snprintf(out, MSG, "BT terminal %s\nGateway offline\nauth rx %u tx %u",
                 online ? "connected" : "offline", auth_rx, auth_tx);
        return;
    }
#endif
    int pending = 0;
    for (struct request *r = requests; r; r = r->next)
        if (active(r)) pending++;
    snprintf(out, MSG, "%s %s\nauth rx %u tx %u\nrequest %s (%d)",
             platform == VITA_BOARD    ? "L2CAP"
             : platform == UNICORN_ARM ? "Unicorn bridge"
                                       : "host wire",
             online ? "connected" : "offline", auth_rx, auth_tx,
             tasks[TASK_NET].paused ? "paused"
             : pending              ? "pending"
                                    : "idle",
             pending);
}
static int name_for(unsigned op, const char *arg, char *name)
{
    if (op == NET_OP_PKG_SYNC) {
        if (*arg || !repo_enabled()) return -EINVAL_;
        strcpy(name, "pkg:sync");
    } else if (op == NET_OP_ECHO) {
        if (!*arg || strlen(arg) > 80) return -EINVAL_;
        for (const char *p = arg; *p; ++p)
            if (*p < 'a' || *p > 'z') return -EINVAL_;
        strcpy(name, "echo:");
        strcat(name, arg);
    } else if (op == NET_OP_PKG_LIST) {
        strcpy(name, "pkg:list");
        if (*arg) {
            if (*arg == '0' || strlen(arg) > 3) return -EINVAL_;
            for (const char *p = arg; *p; ++p)
                if (*p < '0' || *p > '9') return -EINVAL_;
            strcat(name, ":");
            strcat(name, arg);
        }
    } else if (package_op(op)) {
        int rc = bin_can_publish(arg, op == NET_OP_PKG_UPDATE);
        if (rc)
            return rc;
        if (repo_enabled() && !repo_ready()) return -ENODATA_;
        strcpy(name, op == NET_OP_PKG_INSTALL ? "pkg:install:" : "pkg:update:");
        strcat(name, arg);
    } else if (op == NET_OP_PING) {
        if (!*arg)
            arg = "gateway";
        if (*arg == '-' || *arg == '.' || strlen(arg) > 58)
            return -EINVAL_;
        for (const char *q = arg; *q; ++q)
            if (!((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') ||
                  (*q >= '0' && *q <= '9') || *q == '.' || *q == '-'))
                return -EINVAL_;
        strcpy(name, "ping:");
        strcat(name, arg);
    } else {
        if (op != NET_OP_GET && op != NET_OP_GSM)
            return -EINVAL_;
        if (op == NET_OP_GSM && !*arg)
            arg = "status";
        if (!*arg || strlen(arg) >= 60)
            return -EINVAL_;
#ifdef PIOS_PAN
        if (op==NET_OP_GET) {
            for (const char *q=arg;*q;q++) if (*q<33 || *q>126) return -EINVAL_;
            strcpy(name,"get:");
            strcat(name,arg);
            return 0;
        }
#endif
        for (const char *q = arg; *q; ++q)
            if ((*q < 'a' || *q > 'z') && (*q < '0' || *q > '9'))
                return -EINVAL_;
        /* Keep the operation explicit on the wire. GET names cannot select GSM. */
        strcpy(name, op == NET_OP_GSM ? "gsm:" : "get:");
        strcat(name, arg);
    }
    return 0;
}
int net_call(int pid, int notify_local, unsigned op, const char *arg, char *out)
{
    if (op == NET_OP_PKG_LIST && repo_enabled())
        return repo_list(arg, out);
    if (op == NET_OP_INFO) {
        net_info(out);
        return 0;
    }
    if (op == NET_OP_PING_STATUS) {
        struct request *latest = NULL;
        for (struct request *r = requests; r; r = r->next) {
            if (r->pid == pid && r->op == NET_OP_PING &&
                (!latest || r->id > latest->id))
                latest = r;
        }
        strcpy(out, !latest ? "idle" : active(latest) ? "pending" : latest->value.body);
        return 0;
    }
    if (op == NET_OP_RESULT || op == NET_OP_CANCEL || op == NET_OP_WAIT) {
        uint32_t id = ticket(arg);
        if (!id)
            return -EINVAL_;
        struct request *r = find(id);
        if (!r || r->pid != pid)
            return -ENOENT_;
        if (op == NET_OP_WAIT && active(r))
            return -EAGAIN_;
        if (op == NET_OP_CANCEL) {
            if (active(r))
                finish(r, "ECANCELED", 0);
            strcpy(out, "OK");
        } else
            strcpy(out, active(r) ? "pending" : r->value.body);
        return 0;
    }
    char name[NAME];
    int rc = name_for(op, arg, name);
    if (rc)
        return rc;
#ifdef __arm__
    if (direct_login()) return -ENETDOWN_;
#endif
#ifdef PIOS_PAN
    if (op!=NET_OP_PING && op!=NET_OP_GET) return -ENOSYS_;
#endif
    if (!online || tasks[TASK_NET].paused)
        return -ENETDOWN_;
    unsigned owned = 0;
    struct request *oldest = NULL;
    for (struct request *r = requests; r; r = r->next) {
        if (r->pid != pid)
            continue;
        owned++;
        if (r->state == DONE && (!oldest || r->id < oldest->id))
            oldest = r;
    }
    if (sequence == 0x7fffffffu)
        return -ENOSPC_; /* Never recycle tickets in this boot. */
    struct request *r = oldest;
    if (owned >= PER_PID) {
        if (!r) return -EAGAIN_;
    } else {
        r = malloc(sizeof *r);
        if (!r) return -ENOMEM_;
        r->next = requests;
        requests = r;
    }
    r->id = ++sequence;
    r->pid = pid;
    r->notify_local = !!notify_local;
    r->op = op;
    r->progress = r->since = uptime_ms;
    r->gateway = !strcmp(name, "ping:gateway");
    strcpy(r->value.name, name);
    r->state = QUEUED;
    snprintf(out, MSG, "queued %08x", (unsigned)r->id);
    return 0;
}
static void poll_request(char *out, int packages, int fresh)
{
    out[0] = 0;
    if (tasks[TASK_NET].paused)
        return;
    net_tick();
    struct request *head = NULL;
    for (struct request *r = requests; r; r = r->next) {
        if ((fresh ? r->state == QUEUED : active(r)) && package_op(r->op) == packages && (!head || r->id < head->id))
            head = r;
    }
    if (head) {
        if (head->state == QUEUED)
            head->progress = uptime_ms;
        head->state = SENT;
        if (packages && repo_enabled()) {
            char url[MSG];
            int rc = repo_url(package_name(head), url);
            if (rc) finish(head, errno_text(rc), 1);
            else snprintf(out, MSG, "%08x %s", (unsigned)head->id, url);
            return;
        }
        snprintf(out, MSG, "%08x %s", (unsigned)head->id, head->value.name);
    }
}
void net_poll(char *out, int packages) { poll_request(out, packages, 0); }
void net_next(char *out) { poll_request(out, 0, 1); }

void net_fragment(uint32_t id, unsigned offset, const uint8_t *data, unsigned len, char *out)
{
    net_tick();
    struct request *r = find(id);
    if (!r || r->state != SENT || !package_op(r->op)) {
        strcpy(out, "ENOENT");
        return;
    }
    int rc = pkg_write(id, offset, data, len);
    if (rc < 0) {
        strcpy(out, errno_text(rc));
        finish(r, out, 1);
        return;
    }
    r->progress = uptime_ms;
    snprintf(out, MSG, "ack %u", offset + len);
}

void net_complete(const char *packet, char *reply, int packages)
{
    if (strlen(packet) < NET_TICKET + 2 || packet[NET_TICKET] != ' ') {
        strcpy(reply, "EINVAL");
        return;
    }
    char key[NET_TICKET + 1], text[BODY + 1];
    memcpy(key, packet, NET_TICKET);
    key[NET_TICKET] = 0;
    const char *body = packet + NET_TICKET + 1;
    net_tick();
    struct request *r = find(ticket(key));
    if (!r || r->state != SENT || package_op(r->op) != packages) {
        strcpy(reply, "ENOENT");
        return;
    }
    if (packages) {
        int update = r->op == NET_OP_PKG_UPDATE;
        const char *name = package_name(r);
        int rc = pkg_receive(r->id, name, update, body);
        if (rc < 0) {
            strcpy(reply, errno_text(rc));
            finish(r, reply, 1);
        } else {
            strcpy(reply, "OK");
            r->progress = uptime_ms;
            if (rc > 0) {
                if (!*name) strcpy(text, "catalog synchronized");
                else snprintf(text, sizeof text, "%s /bin/%s", update ? "updated" : "installed", name);
                finish(r, text, 1);
            }
        }
        return;
    }
    if (strlen(body) > BODY) {
        strcpy(reply, "EINVAL");
        return;
    }
    if (r->gateway && !strcmp(body, "pong"))
        snprintf(text, sizeof text, "gateway pong %u ms (incl. poll)", uptime_ms - r->since);
    else
        strcpy(text, body);
    finish(r, text, 1);
    klog("net", r->op == NET_OP_PING ? "ping" : "fetch", "reply");
    strcpy(reply, "OK");
}
