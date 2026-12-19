#include <stdio.h>
#include <string.h>
#include "syscode.h"
#include "pios.h"
#include "channel.h"
#include "drivers/bluetooth/mailbox.h"
#include "net/bluetooth/bt_inquiry.h"

enum { LOCAL_CID = 0x40, PSM = 0x1003, QUEUE = 8,
       TX_GAP_MS = 15, PAGE_RETRY_MS = 2000, DROP_WAIT_MS = 4000 };
enum state { OFF, WAIT, PAGING, OPENING, CONFIG, ONLINE, CLOSING,
             PAUSED, BT_DROP_SEND, BT_DROP_WAIT, BT_DROP_UNKNOWN };
static struct {
    enum state state;
    uint8_t peer[6];
    uint8_t listen, page_scan, address_read, accept_pending, authenticated;
    uint8_t local_addr[6];
    uint32_t scan_at;
    unsigned since, handle, remote, configured, last_rx;
    int peer_closed;
    unsigned probe, probe_at, acl_size, credits, in_flight, completed, stalls;
    unsigned local_modes, peer_modes, peer_query, mailbox_clear;
    uint32_t credit_at, early;
    int last_acl;
    uint8_t input[1030];
    unsigned used, expected;
    struct {
        uint8_t bytes[LINK_MTU + 9];
        unsigned size;
    } out[QUEUE];
    unsigned head, count, sent;
    uint32_t monitor_rx, monitor_tx, monitor_at;
    uint8_t monitor_recent, safe_wait, scan_after_pause, control_blocked;
    uint8_t have_handle, page_now, reconnect_after_drop, rx_seen, last_disconnect;
    uint32_t menu_revision, attempts, last_poll, max_poll_gap;
} link;
static struct inquiry discover;
static struct {
    uint32_t generation, next, slot[QUEUE], handed, handed_at;
} tagged_tx;

/* Entered the transport's active poll path, even if there was no traffic. */
static uint32_t link_polls;

/* Keep recent link activity across resets of the ACL state. No per-poll
 * formatting, allocation or I/O. Counters are sampled before receive(). */
enum { HISTORY = 20 };
struct sample {
    uint32_t at, idle, gap, rx, tx, completed, queued, flight, longest;
    const char *task;
};
static struct sample recent[HISTORY], frozen[HISTORY];
static unsigned cursor, samples, peak_gap, sampled_at, frozen_count;
static unsigned reason_code, incident_id, frozen_credits, frozen_state;

static unsigned longest;
static const char *longest_task;

/* Called with static task names from the scheduler only. */
void channel_work(const char *task, unsigned elapsed)
{
    if (elapsed > longest) {
        longest = elapsed;
        longest_task = task;
    }
}

static void sample_link(uint32_t now)
{
    struct sample *s = &recent[cursor];
    *s = (struct sample){now, now - link.last_rx, peak_gap, link.monitor_rx,
                        link.monitor_tx, link.completed, link.count, link.in_flight, longest,
                        longest ? longest_task : "none"};
    longest = 0;
    cursor = (cursor + 1) % HISTORY;
    if (samples < HISTORY) samples++;
    peak_gap = 0;
    sampled_at = now;
}

static void freeze_link(unsigned reason)
{
    /* A failed page or configuration retry must not replace the last
     * working connection's history with stale counters. */
    if (link.state != ONLINE && link.state != CLOSING &&
        link.state != BT_DROP_WAIT && link.state != BT_DROP_SEND) return;
    sample_link(sys_timer_ms());
    reason_code = reason;
    frozen_state = link.state;
    frozen_credits = link.credits;
    incident_id++;
    frozen_count = samples;
    for (unsigned i = 0; i < samples; i++)
        frozen[i] = recent[(cursor + HISTORY - 1 - i) % HISTORY];
}

void channel_incident(const char *page, char *out)
{
    unsigned i = 0;
    for (; *page; page++) {
        if (*page < '0' || *page > '9' || i >= HISTORY) {
            strcpy(out, "EINVAL");
            return;
        }
        i = i * 10 + *page - '0';
    }
    if (i >= frozen_count) { strcpy(out, "(empty)"); return; }
    const struct sample *s = &frozen[i];
    snprintf(out, MSG, "BT#%u %u/%u reason=%u state=%u\n%u ms idle=%u gap=%u\nrx=%u tx=%u done=%u\nqueued=%u flight=%u/%u\nmax=%s %u ms",
             incident_id, i + 1, frozen_count, reason_code, frozen_state, s->at,
             s->idle, s->gap, s->rx, s->tx, s->completed, s->queued, s->flight, frozen_credits,
             s->task, s->longest);
}

static unsigned get16(const uint8_t *p)
{
    return p[0] | (p[1] << 8);
}

static void put16(uint8_t *p, unsigned value)
{
    p[0] = value;
    p[1] = value >> 8;
}

/* LMP feature page zero, as returned by Read [Remote] Supported Features.
 * Bit 4 distinguishes a successful BR-only result from an unanswered query. */
static unsigned modes(const uint8_t *f)
{
    return 16 | ((f[3] >> 1) & 3) | ((f[4] >> 5) & 4) | ((f[5] & 1) << 3);
}

void channel_authenticated(void)
{
    link.authenticated = 1;
    link.last_rx = sys_timer_ms();
}

int channel_listener(char *out, unsigned cap)
{
    if (!link.listen) return 0;
    if (link.address_read != 2) snprintf(out, cap, "BT direct: no address");
    else {
        const uint8_t *a = link.local_addr;
        snprintf(out, cap, "BT direct %s\n%02X:%02X:%02X:%02X:%02X:%02X",
                 channel_ready() ? (link.authenticated ? "active" : "auth") :
                 link.page_scan == 2 && link.state == WAIT ? "listening" : "idle",
                 a[5], a[4], a[3], a[2], a[1], a[0]);
    }
    return 1;
}

void channel_probe(void) { link.probe = 1; }

void channel_report(char *out)
{
    snprintf(out, MSG, "local=%u peer=%u acl=%u credits=%u pending=%u completed=%u clear=%u stalls=%u early=%u",
             link.local_modes, link.peer_modes, link.acl_size, link.credits,
             link.in_flight, link.completed, link.mailbox_clear, link.stalls, link.early);
}

static void transmit(const uint8_t *p, unsigned n)
{
    link.last_acl = p[0] == 2;
    bt_transmit(p, n);
    link.sent = sys_timer_ms();
}

static void transition(enum state next)
{
    if (next == ONLINE) {
        sampled_at = link.last_rx = sys_timer_ms();
        cursor = samples = peak_gap = longest = 0;
    }
    link.authenticated = 0;
    link.rx_seen = 0;
    if (next != CLOSING)
        link.peer_closed = 0;
    link.state = next;
    link.since = sys_timer_ms();
    ++link.menu_revision;
    ++tagged_tx.generation;
    tagged_tx.handed=0;
}

static void clear_acl(void)
{
    link.count = link.head = link.configured = 0;
    link.handle = link.remote = 0;
    link.have_handle = 0;
    link.in_flight = link.peer_query = link.peer_modes = 0;
}

static void wait_arch(int known_idle)
{
    if (known_idle)
        clear_acl();
    link.safe_wait = known_idle;
    link.page_now = 0;
    transition(WAIT);
}

static void manual_paused(uint32_t now)
{
    clear_acl();
    transition(PAUSED);
    if (link.scan_after_pause && !link.control_blocked)
        discover.since = now; /* Start the deadline only after ACL is gone. */
    link.scan_after_pause = 0;
}

static void start_drop(int reconnect)
{
    link.count = link.head = 0; /* Do not send queued data on a closing link. */
    link.reconnect_after_drop = reconnect;
    transition(BT_DROP_SEND);
}

static void finish_drop(uint32_t now)
{
    if (link.reconnect_after_drop) {
        link.reconnect_after_drop = 0;
        wait_arch(1);
        link.page_now = 1;
    } else {
        manual_paused(now);
    }
}

struct bt_menu_status channel_bt_status(void)
{
    struct bt_menu_status s = {
        .busca=discover.result, .found=discover.count, .capped=discover.capped,
        .hci_status=discover.error, .revision=link.menu_revision + discover.revision,
        .last_disconnect=link.last_disconnect, .attempts=link.attempts,
        .rx_idle_ms=link.state == ONLINE && link.rx_seen ? sys_timer_ms() - link.last_rx : 0,
        .max_poll_gap_ms=link.max_poll_gap,
    };
    switch (link.state) {
    case OFF:           s.arch = BT_ARCH_UNAVAILABLE; break;
    case WAIT:          s.arch = BT_ARCH_WAIT; break;
    case ONLINE:        s.arch = BT_ARCH_CONNECTED; break;
    case PAUSED:        s.arch = BT_ARCH_PAUSED; break;
    case BT_DROP_SEND:
    case BT_DROP_WAIT:  s.arch = BT_ARCH_STOPPING; break;
    case BT_DROP_UNKNOWN: s.arch = BT_ARCH_UNKNOWN; break;
    default:            s.arch = BT_ARCH_BUSY; break;
    }
    if (link.scan_after_pause) s.busca = BT_BUSCA_WAIT_LINK;
    s.may_pause = link.state == ONLINE || (link.state == WAIT && link.safe_wait);
    s.may_connect = link.state == PAUSED && discover.phase == INQ_IDLE;
    s.may_scan = s.may_pause || s.may_connect;
    s.may_cancel = link.scan_after_pause || discover.phase == INQ_SEND ||
                   discover.phase == INQ_RUNNING;
    s.may_reconnect = !link.control_blocked && (link.state == ONLINE ||
                      link.state == WAIT || s.may_connect ||
                      (link.state == BT_DROP_UNKNOWN && link.have_handle));
    return s;
}

const char *channel_bt_name(unsigned index)
{
    return index < discover.count ? discover.peer[index].name : "";
}

int channel_bt_do(enum bt_menu_action action, uint32_t now)
{
    struct bt_menu_status s = channel_bt_status();
    if (action == BT_MENU_CANCEL) {
        if (!s.may_cancel) return 0;
        if (link.scan_after_pause) {
            link.scan_after_pause = 0;
            ++link.menu_revision;
        }
        inquiry_cancel(&discover, now, BT_BUSCA_CANCELLED);
        return 1;
    }
    if (link.control_blocked)
        return 0;
    if (action == BT_MENU_RECONNECT && s.may_reconnect) {
        if (link.state == ONLINE || link.state == BT_DROP_UNKNOWN ||
            (link.state == WAIT && !link.safe_wait && link.have_handle)) {
            start_drop(1);
        } else {
            if (link.state == PAUSED)
                wait_arch(1);
            /* If paging timed out without a handle, keep the ordinary retry
             * delay. There is no confirmed ACL to disconnect. */
            if (link.safe_wait)
                link.page_now = 1;
        }
        return 1;
    }
    if (action == BT_MENU_CONNECT && s.may_connect) {
        wait_arch(1); /* Reuses the Arch address copied at boot. */
        return 1;
    }
    if (action == BT_MENU_SCAN && link.state == PAUSED && s.may_scan) {
        inquiry_start(&discover, now);
        return 1;
    }
    if ((action == BT_MENU_PAUSE && s.may_pause) || (action == BT_MENU_SCAN && s.may_scan)) {
        link.scan_after_pause = action == BT_MENU_SCAN;
        if (link.scan_after_pause)
            inquiry_start(&discover, now);
        if (link.state == WAIT) {
            manual_paused(now);
        } else {
            start_drop(0);
        }
        return 1;
    }
    return 0;
}

void channel_bt_guard(int blocked, uint32_t now)
{
    link.control_blocked = !!blocked;
    if (blocked)
        (void)channel_bt_do(BT_MENU_CANCEL, now);
}

static void drop_unknown(void)
{
    if (link.scan_after_pause) {
        link.scan_after_pause = 0;
        inquiry_finish(&discover, BT_BUSCA_REJECTED, 0);
    }
    klog("bt", "disconnect", "unconfirmed");
    transition(BT_DROP_UNKNOWN);
}

static int queue_data(unsigned cid, const uint8_t *payload, unsigned length)
{
    if (length > LINK_MTU || link.count == QUEUE)
        return 0;
    unsigned slot = (link.head + link.count++) % QUEUE;
    tagged_tx.slot[slot]=0;
    uint8_t *p = link.out[slot].bytes;
    p[0] = 2;
    put16(p+1, 0x2000 | link.handle);
    put16(p+3, length + 4);
    put16(p+5, length);
    put16(p+7, cid);
    memcpy(p+9, payload, length);
    link.out[slot].size = length + 9;
    return 1;
}

int channel_ready(void)
{
    return link.state == ONLINE;
}

/* A preview may queue one part, only behind an empty software queue.
 * This is not a hardware or mailbox ACK. channel_poll still paces all TX. */
int channel_idle(void)
{
    return channel_ready() && !link.count;
}

struct channel_stats channel_monitor(void)
{
    return (struct channel_stats){
        .rx = link.monitor_rx, .tx = link.monitor_tx, .polls = link_polls,
        .connected = channel_ready(),
        .recent = channel_ready() && link.monitor_recent
    };
}

int channel_send(const uint8_t *data, unsigned length)
{
    return channel_ready() && queue_data(link.remote, data, length);
}

int channel_send_tracked(const uint8_t *data, unsigned length, struct channel_tx_ticket *ticket)
{
    if (!ticket)
        return 0;
    unsigned slot=(link.head+link.count)%QUEUE;
    if (!channel_send(data,length))
        return 0;
    if (++tagged_tx.next==0)
        ++tagged_tx.next;
    tagged_tx.slot[slot]=tagged_tx.next;
    *ticket=(struct channel_tx_ticket){tagged_tx.generation,tagged_tx.next};
    return 1;
}

enum channel_tx_state channel_tx_status(const struct channel_tx_ticket *ticket, uint32_t *at_ms)
{
    if (!channel_ready() || !ticket || !ticket->serial || ticket->generation!=tagged_tx.generation)
        return CHANNEL_TX_LOST;
    if (ticket->serial==tagged_tx.handed) {
        if (at_ms)
            *at_ms=tagged_tx.handed_at;
        return CHANNEL_TX_HANDED;
    }
    for (unsigned i=0; i<link.count; ++i)
        if (tagged_tx.slot[(link.head+i)%QUEUE]==ticket->serial)
            return CHANNEL_TX_QUEUED;
    return CHANNEL_TX_LOST;
}

static void send_disconnect(void)
{
    uint8_t command[] = {1,6,4,3,0,0,0x13};
    put16(command+4, link.handle);
    transmit(command, sizeof command);
}

static void close_link(void)
{
    send_disconnect();
    link.count = 0;
    transition(CLOSING);
}

static void signaling(const uint8_t *p, unsigned n)
{
    uint8_t id = p[1];
    unsigned code = p[0];
    p += 4;
    if (code == 2 && n == 4 && link.listen) {
        unsigned scid = get16(p+2);
        unsigned result = get16(p) != PSM ? 2 : scid < 0x40 ? 6 :
                          link.state != OPENING || link.count > QUEUE-2 ? 4 : 0;
        uint8_t rsp[] = {3,id,8,0,0,0,0,0,0,0,0,0};
        put16(rsp+4, result ? 0 : LOCAL_CID);
        put16(rsp+6, scid);
        put16(rsp+8, result);
        if (!queue_data(1, rsp, sizeof rsp) || result) return;
        link.remote = scid;
        uint8_t config[] = {4,2,8,0,0,0,0,0,1,2,LINK_RX_MTU & 255,LINK_RX_MTU >> 8};
        put16(config+4, scid);
        queue_data(1, config, sizeof config);
        transition(CONFIG);
    } else if (code == 10 && n == 2) {
        // Basic mode only. Report no optional L2CAP features.
        uint8_t info[] = {11,id,8,0,p[0],p[1],0,0,0,0,0,0};
        if (get16(p) != 2) {
            info[2] = 4;
            info[6] = 1;
        }
        queue_data(1, info, info[2]+4);
    } else if (!link.listen && code == 3 && n == 8 && id == 1 && link.state == OPENING) {
        unsigned result = get16(p+4);
        if (result == 1)
            return;
        if (result || get16(p+2) != LOCAL_CID || get16(p) < 0x40) {
            close_link();
            return;
        }
        link.remote = get16(p);
        uint8_t config[] = {4,2,8,0,0,0,0,0,1,2,LINK_RX_MTU & 255,LINK_RX_MTU >> 8};
        put16(config+4, link.remote);
        queue_data(1, config, sizeof config);
        transition(CONFIG);
    } else if (code == 4 && n >= 4 && get16(p) == LOCAL_CID && link.state == CONFIG) {
        uint8_t response[] = {5,id,6,0,0,0,0,0,0,0};
        put16(response+4, link.remote);
        queue_data(1, response, sizeof response);
        link.configured |= 1;
    } else if (code == 5 && n >= 6 && id == 2 && link.state == CONFIG) {
        if (get16(p+4) != 0) {
            close_link();
            return;
        }
        link.configured |= 2;
    } else if (code == 6 && n == 4 && get16(p) == LOCAL_CID) {
        uint8_t response[] = {7,id,4,0,p[0],p[1],p[2],p[3]};
        link.count = 0;
        queue_data(1, response, sizeof response);
        link.peer_closed = 1;
        transition(CLOSING);
    }
    if (link.state == CONFIG && link.configured == 3)
        transition(ONLINE);
}

static void acl(const uint8_t *p, unsigned n)
{
    if ((link.state != OPENING && link.state != CONFIG &&
         link.state != ONLINE && link.state != CLOSING) ||
        n < 9 || (get16(p+1) & 0xfff) != link.handle ||
        (p[2] & 0x30) == 0x10 || get16(p+5) != n-9)
        return;
    unsigned cid = get16(p+7);
    p += 9;
    n -= 9;
    if (cid == LOCAL_CID && channel_ready() && n && n <= LINK_RX_MTU) {
        ++link.monitor_rx;
        if (!link.listen) link.last_rx = sys_timer_ms();
        link.rx_seen = 1;
        channel_request(p,n);
    }
    if (cid != 1)
        return;
    while (n >= 4) {
        unsigned length = get16(p+2);
        if (length > n-4)
            return;
        signaling(p,length);
        p += length+4;
        n -= length+4;
    }
}

static void event(const uint8_t *p)
{
    if (p[1] == 0x0e && p[2] >= 4) {
        unsigned op = get16(p + 4);
        if (link.listen && op == 0x1009 && link.address_read == 1) {
            if (p[2] == 10 && !p[6]) {
                memcpy(link.local_addr, p+7, 6);
                link.address_read = 2;
            } else link.address_read = 3;
        } else if (link.listen && op == 0x0c1a && link.page_scan == 1) {
            link.page_scan = p[6] ? 3 : 2;
            if (p[6]) klog("bt", "page scan", "failed");
        } else if (op == 0x1003 && link.probe == 2) {
            if (!p[6] && p[2] == 12) link.local_modes = modes(p + 7);
            link.probe = 3;
        } else if (op == 0x1005 && link.probe == 4) {
            if (!p[6] && p[2] == 11) {
                link.acl_size = get16(p + 7);
                link.credits = get16(p + 10);
            }
            link.probe = 0;
        }
    }
    if (link.listen && p[1] == 4 && p[2] == 10 && p[12] == 1 &&
        link.state == WAIT && link.page_scan == 2 && !link.control_blocked) {
        memcpy(link.peer, p+3, 6);
        link.accept_pending = 1;
        transition(PAGING);
        return;
    }
    if (link.have_handle && p[1] == 0x0b && p[2] == 11 && !p[3] &&
        get16(p + 4) == link.handle)
        link.peer_modes = modes(p + 6);
    if (link.have_handle && p[1] == 0x13 && p[2] >= 1 && p[2] == 1 + 4 * p[3]) {
        for (unsigned i = 0; i < p[3]; ++i) {
            if (get16(p + 4 + 4*i) != link.handle) continue;
            unsigned done = get16(p + 6 + 4*i);
            if (done > link.in_flight) done = link.in_flight;
            link.in_flight -= done;
            link.completed += done;
            if (done) link.credit_at = sys_timer_ms();
        }
        return;
    }
    if (link.state == PAUSED) {
        inquiry_event(&discover, p);
        return;
    }
    int dropping = link.state == BT_DROP_SEND || link.state == BT_DROP_WAIT ||
                   link.state == BT_DROP_UNKNOWN;
    if (link.have_handle && p[1] == 5 && p[2] == 4 && !p[3] &&
        get16(p+4) == link.handle) {
        char reason[16];
        freeze_link(p[6]);
        link.last_disconnect = p[6];
        sprintf(reason, "reason=%u", (unsigned)p[6]);
        klog("bt", "disconnect", reason);
        if (dropping)
            finish_drop(sys_timer_ms());
        else
            wait_arch(1);
        return;
    }
    if (link.have_handle && p[1] == 0x0f && p[2] == 4 &&
        p[3] && get16(p+5) == 0x0406) {
        /* Unknown Connection Identifier confirms that the target is gone.
         * Success in Command Status only means Disconnect was accepted. */
        if (p[3] == 0x02) {
            if (link.state == BT_DROP_WAIT || link.state == BT_DROP_UNKNOWN)
                finish_drop(sys_timer_ms());
            else if (link.state == CLOSING && !link.peer_closed)
                wait_arch(1);
            return;
        }
        if (link.state == BT_DROP_WAIT)
            drop_unknown();
    }
    if (dropping)
        return;
    if ((link.state == PAGING || (link.state == WAIT && !link.safe_wait)) &&
        p[1] == 3 && p[2] == 11 && !memcmp(p+6, link.peer, 6)) {
        if (p[3]) {
            /* Connection Complete is terminal for the paging attempt.
             * ACL Already Exists does not prove the controller idle. */
            wait_arch(p[3] != 0x0b);
            return;
        }
        link.handle = get16(p+4) & 0xfff;
        link.have_handle = 1;
        link.in_flight = link.peer_modes = 0;
        link.peer_query = link.local_modes != 0;
        link.configured = link.count = link.head = 0;
        uint8_t open[] = {2,1,4,0,PSM & 255,PSM >> 8,LOCAL_CID,0};
        if (!link.listen) queue_data(1, open, sizeof open);
        transition(OPENING);
    } else if (link.state == PAGING && p[1] == 15 && p[2] == 4 && p[3] &&
               get16(p+5) == (link.listen ? 0x409 : 0x405)) {
        wait_arch(0); /* A rejected command alone is not a link-state proof. */
    }
}

static void receive(void)
{
    unsigned n = bt_receive_begin();
    if (!n)
        return;
    for (unsigned i = 0; i < n; ++i) {
        uint8_t byte = bt_receive_byte(i);
        if (!link.used && byte != 2 && byte != 4)
            continue;
        if (link.used < sizeof link.input)
            link.input[link.used] = byte;
        ++link.used;
        if (link.input[0] == 4 && link.used == 3)
            link.expected = 3 + byte;
        if (link.input[0] == 2 && link.used == 5)
            link.expected = 5 + get16(link.input+3);
        if (link.used == link.expected) {
            if (link.input[0] == 4)
                event(link.input);
            else if (link.used <= sizeof link.input)
                acl(link.input, link.used);
            link.used = link.expected = 0;
        }
    }
    bt_receive_end();
}

void channel_start(const uint8_t *peer)
{
    static const uint8_t passive[6] = {0};
    link.listen = !memcmp(peer, passive, 6);
    memcpy(link.peer, peer, 6);
    wait_arch(1);
}

void channel_poll(void)
{
    if (link.state == OFF)
        return;
    uint32_t poll_started = sys_timer_ms();
    uint32_t gap = poll_started - link.last_poll;
    if (link_polls && gap > link.max_poll_gap)
        link.max_poll_gap = gap;
    if (link.state == ONLINE) {
        if (link_polls && gap > peak_gap) peak_gap = gap;
        if (poll_started - sampled_at >= 1000) sample_link(poll_started);
    }
    link.last_poll = poll_started;
    if (link_polls != UINT32_MAX)
        ++link_polls;
    uint32_t previous_rx = link.monitor_rx;
    receive();
    unsigned now = sys_timer_ms();
    if (link.monitor_rx != previous_rx) {
        link.monitor_at = now;
        link.monitor_recent = 1;
    }
    if (!channel_ready() || now - link.monitor_at >= 1500)
        link.monitor_recent = 0;
    unsigned age = now - link.since;
    int tx_slot = now - link.sent >= TX_GAP_MS;
    /* Probe before paging, with bounded waits on older controllers. */
    if (link.probe && link.state == WAIT && !link.control_blocked) {
        if (link.probe == 2 || link.probe == 4) {
            if (now - link.probe_at < 300) return;
            link.probe = link.probe == 2 ? 3 : 0;
        }
        if (link.probe && tx_slot) {
            uint8_t cmd[] = {1, link.probe == 1 ? 3 : 5, 0x10, 0};
            transmit(cmd, sizeof cmd);
            ++link.probe;
            link.probe_at = now;
            return;
        }
    }
    if (link.listen && link.state == WAIT && !link.control_blocked) {
        if (!tx_slot) return;
        if (!link.address_read) {
            const uint8_t read_addr[] = {1,9,0x10,0};
            transmit(read_addr, sizeof read_addr);
            link.scan_at = now;
            link.address_read = 1;
        } else if (link.address_read == 1 && now-link.scan_at >= 1000) {
            link.address_read = 3;
        } else if (link.address_read > 1 && !link.page_scan) {
            const uint8_t enable[] = {1,0x1a,0x0c,1,2}; /* page scan, no inquiry */
            transmit(enable, sizeof enable);
            link.page_scan = 1;
            link.scan_at = now;
        } else if (link.page_scan == 1 && now-link.scan_at >= 1000) {
            link.page_scan = 3;
            klog("bt", "page scan", "timeout");
        }
        return;
    }
    if (link.listen && link.state == PAGING && link.accept_pending && tx_slot) {
        uint8_t accept[] = {1,9,4,7,0,0,0,0,0,0,1};
        memcpy(accept+4, link.peer, 6);
        transmit(accept, sizeof accept);
        link.accept_pending = 0;
        link.attempts++;
        return;
    }
    if (link.state == ONLINE && link.peer_query && tx_slot && !link.count) {
        uint8_t cmd[] = {1,0x1b,4,2,0,0};
        put16(cmd+4, link.handle);
        transmit(cmd, sizeof cmd);
        link.peer_query = 0;
        return;
    }
    if (link.state == PAUSED) {
        static const uint8_t scan[] = {1,1,4,5,0x33,0x8b,0x9e,6,0};
        static const uint8_t cancel[] = {1,2,4,0};
        switch (inquiry_tick(&discover, now, tx_slot)) {
        case INQ_START_TX:  transmit(scan, sizeof scan); break;
        case INQ_CANCEL_TX: transmit(cancel, sizeof cancel); break;
        default: break;
        }
        return;
    }
    if (link.state == BT_DROP_SEND && tx_slot) {
        send_disconnect();
        transition(BT_DROP_WAIT);
        return;
    }
    if ((link.state == BT_DROP_SEND || link.state == BT_DROP_WAIT) && age >= DROP_WAIT_MS) {
        drop_unknown();
        return;
    }
    // The authenticated bridge normally polls every second. Let slow GETs
    // finish. If the peer closed L2CAP, send its response before HCI Disconnect.
    if (link.state == ONLINE && now - link.last_rx >= (link.listen && !link.authenticated ? 5000u : 20000u) && tx_slot) {
        klog("bt", "rx", "timeout");
        close_link();
        return;
    }
    if (link.state == CLOSING && link.peer_closed && !link.count && tx_slot) {
        link.peer_closed = 0;
        close_link();
        return;
    }
    if (link.state == WAIT && !link.control_blocked && tx_slot &&
        (link.page_now || age >= PAGE_RETRY_MS)) {
        uint8_t create[] = {1,5,4,13,0,0,0,0,0,0,0x18,0xcc,1,0,0,0,1};
        memcpy(create+4, link.peer, 6);
        transmit(create, sizeof create);
        link.page_now = 0;
        if (link.attempts != UINT32_MAX)
            ++link.attempts;
        transition(PAGING);
    } else if (link.state == PAGING && age > 15000) {
        wait_arch(0);
    } else if ((link.state == OPENING || link.state == CONFIG) && age > 10000) {
        close_link();
    } else if (link.state == CLOSING && age > 2000) {
        /* Retry once against the known ACL before considering it unknown. */
        start_drop(1);
    } else if (link.count) {
        /* The controller may leave TX_SIZE latched. A completion draining
         * every ACL also proves it consumed the last ACL mailbox. It cannot
         * release a subsequent HCI command. Otherwise keep legacy pacing. */
        if (link.credits && link.in_flight >= link.credits) {
            if (now - link.credit_at > 3000 && tx_slot) {
                ++link.stalls;
                klog("bt", "credits", "timeout");
                close_link();
            }
            return;
        }
        if (link.credits && link.completed && link.acl_size >= LINK_MTU + 4 &&
            link.state == ONLINE) {
            int consumed = link.last_acl && !link.in_flight;
            if (bt_tx_free()) link.mailbox_clear = 1;
            else if (!consumed && (link.mailbox_clear || !tx_slot)) return;
            if (!tx_slot) ++link.early;
        } else if (!tx_slot) return;
        const uint8_t *p = link.out[link.head].bytes;
        transmit(p, link.out[link.head].size);
        if (!link.in_flight++) link.credit_at = link.sent;
        if (channel_ready() && get16(p+7) == link.remote) {
            ++link.monitor_tx;
            link.monitor_at = link.sent;
            link.monitor_recent = 1;
            if (tagged_tx.slot[link.head]) {
                tagged_tx.handed=tagged_tx.slot[link.head];
                tagged_tx.handed_at=link.sent;
            }
        }
        tagged_tx.slot[link.head]=0;
        link.head = (link.head+1) % QUEUE;
        --link.count;
    }
}
