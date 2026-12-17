#include <stdio.h>
#include <string.h>
#include "syscode.h"
#include "pios.h"
#include "channel.h"
#include "drivers/bluetooth/mailbox.h"
#include "net/bluetooth/bt_inquiry.h"

enum { LOCAL_CID = 0x40, PSM = 0x1003, QUEUE = 8 };
enum state { OFF, WAIT, PAGING, OPENING, CONFIG, ONLINE, CLOSING,
             PAUSED, BT_DROP_SEND, BT_DROP_WAIT, BT_DROP_UNKNOWN };
static struct {
    enum state state;
    uint8_t peer[6];
    unsigned since, handle, remote, configured, last_rx;
    int peer_closed;
    uint8_t input[1030];
    unsigned used, expected;
    struct {
        uint8_t bytes[LINK_MTU + 9];
        unsigned size;
    } out[QUEUE];
    unsigned head, count, sent;
    uint32_t monitor_rx, monitor_tx, monitor_at;
    uint8_t monitor_recent, safe_wait, scan_after_pause, control_blocked;
    uint32_t menu_revision;
} link;
static struct inquiry discover;
static struct {
    uint32_t generation, next, slot[QUEUE], handed, handed_at;
} tagged_tx;

/* Entered the transport's active poll path, even if there was no traffic. */
static uint32_t link_polls;

static unsigned get16(const uint8_t *p)
{
    return p[0] | (p[1] << 8);
}

static void put16(uint8_t *p, unsigned value)
{
    p[0] = value;
    p[1] = value >> 8;
}

static void transmit(const uint8_t *p, unsigned n)
{
    bt_transmit(p, n);
    link.sent = sys_timer_ms();
}

static void transition(enum state next)
{
    if (next == ONLINE)
        link.last_rx = sys_timer_ms();
    if (next != CLOSING)
        link.peer_closed = 0;
    link.state = next;
    link.since = sys_timer_ms();
    ++link.menu_revision;
    ++tagged_tx.generation;
    tagged_tx.handed=0;
}

static void wait_arch(int known_idle)
{
    link.safe_wait = known_idle;
    transition(WAIT);
}

static void manual_paused(uint32_t now)
{
    link.count = link.head = link.configured = 0;
    link.handle = link.remote = 0;
    transition(PAUSED);
    if (link.scan_after_pause && !link.control_blocked)
        discover.since = now; /* Start the deadline only after ACL is gone. */
    link.scan_after_pause = 0;
}

struct bt_menu_status channel_bt_status(void)
{
    struct bt_menu_status s = {
        .busca=discover.result, .found=discover.count, .capped=discover.capped,
        .hci_status=discover.error, .revision=link.menu_revision + discover.revision,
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
            link.head = link.count = 0; /* No more service packets. */
            transition(BT_DROP_SEND);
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

static void manual_drop_unknown(void)
{
    if (link.scan_after_pause) {
        link.scan_after_pause = 0;
        inquiry_finish(&discover, BT_BUSCA_REJECTED, 0);
    }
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

static void close_link(void)
{
    uint8_t command[] = {1,6,4,3,0,0,0x13};
    put16(command+4, link.handle);
    transmit(command, sizeof command);
    link.count = 0;
    transition(CLOSING);
}

static void signaling(const uint8_t *p, unsigned n)
{
    uint8_t id = p[1];
    unsigned code = p[0];
    p += 4;
    if (code == 10 && n == 2) {
        // Basic mode only. Report no optional L2CAP features.
        uint8_t info[] = {11,id,8,0,p[0],p[1],0,0,0,0,0,0};
        if (get16(p) != 2) {
            info[2] = 4;
            info[6] = 1;
        }
        queue_data(1, info, info[2]+4);
    } else if (code == 3 && n == 8 && id == 1 && link.state == OPENING) {
        unsigned result = get16(p+4);
        if (result == 1)
            return;
        if (result || get16(p+2) != LOCAL_CID || get16(p) < 0x40) {
            close_link();
            return;
        }
        link.remote = get16(p);
        uint8_t config[] = {4,2,8,0,0,0,0,0,1,2,LINK_MTU,0};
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
    if (cid == LOCAL_CID && channel_ready() && n && n <= LINK_MTU) {
        ++link.monitor_rx;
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
    if (link.state == PAUSED) {
        inquiry_event(&discover, p);
        return;
    }
    if (link.state == BT_DROP_SEND || link.state == BT_DROP_WAIT ||
        link.state == BT_DROP_UNKNOWN) {
        if (p[1] == 5 && p[2] == 4 && !p[3] && get16(p+4) == link.handle) {
            manual_paused(sys_timer_ms());
        } else if (link.state == BT_DROP_WAIT && p[1] == 0x0f && p[2] == 4 &&
                   p[3] && get16(p+5) == 0x0406) {
            manual_drop_unknown();
        }
        return;
    }
    if ((link.state == PAGING || (link.state == WAIT && !link.safe_wait)) &&
        p[1] == 3 && p[2] == 11 && !memcmp(p+6, link.peer, 6)) {
        if (p[3]) {
            /* Connection Complete is terminal for the paging attempt.
             * ACL Already Exists does not prove the controller idle. */
            wait_arch(p[3] != 0x0b);
            return;
        }
        link.handle = get16(p+4) & 0xfff;
        link.configured = link.count = 0;
        uint8_t open[] = {2,1,4,0,PSM & 255,PSM >> 8,LOCAL_CID,0};
        queue_data(1, open, sizeof open);
        transition(OPENING);
    } else if ((link.state == OPENING || link.state == CONFIG ||
                link.state == ONLINE || link.state == CLOSING) &&
               p[1] == 5 && p[2] == 4 && !p[3] && get16(p+4) == link.handle) {
        char reason[16];
        sprintf(reason, "reason=%u", (unsigned)p[6]);
        klog("bt", "disconnect", reason);
        link.count = 0;
        wait_arch(1);
    } else if (link.state == PAGING && p[1] == 15 && p[2] == 4 && p[3] &&
               get16(p+5) == 0x405) {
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
    memcpy(link.peer, peer, 6);
    wait_arch(1);
}

void channel_poll(void)
{
    if (link.state == OFF)
        return;
    if (link_polls != UINT32_MAX)
        ++link_polls;
    uint32_t previous_rx = link.monitor_rx;
    receive();
    unsigned now = sys_timer_ms();
    if (link.monitor_rx != previous_rx) {
        link.last_rx = now;
        link.monitor_at = now;
        link.monitor_recent = 1;
    }
    if (!channel_ready() || now - link.monitor_at >= 1500)
        link.monitor_recent = 0;
    unsigned age = now - link.since;
    int tx_slot = now - link.sent >= 15;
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
        uint8_t command[] = {1,6,4,3,0,0,0x13};
        put16(command + 4, link.handle);
        transmit(command, sizeof command);
        transition(BT_DROP_WAIT);
        return;
    }
    if ((link.state == BT_DROP_SEND || link.state == BT_DROP_WAIT) && age >= 4000) {
        manual_drop_unknown();
        return;
    }
    // The authenticated bridge normally polls every second. Let slow GETs
    // finish. If the peer closed L2CAP, send its response before HCI Disconnect.
    if (link.state == ONLINE && now - link.last_rx >= 20000 && tx_slot) {
        klog("bt", "rx", "timeout");
        close_link();
        return;
    }
    if (link.state == CLOSING && link.peer_closed && !link.count && tx_slot) {
        link.peer_closed = 0;
        close_link();
        return;
    }
    if (link.state == WAIT && !link.control_blocked && age >= 2000) {
        uint8_t create[] = {1,5,4,13,0,0,0,0,0,0,0x18,0xcc,1,0,0,0,1};
        memcpy(create+4, link.peer, 6);
        transmit(create, sizeof create);
        transition(PAGING);
    } else if (link.state == PAGING && age > 15000) {
        wait_arch(0);
    } else if ((link.state == OPENING || link.state == CONFIG) && age > 10000) {
        close_link();
    } else if (link.state == CLOSING && age > 2000) {
        wait_arch(0);
    } else if (link.count && now - link.sent >= 15) {
        const uint8_t *p = link.out[link.head].bytes;
        transmit(p, link.out[link.head].size);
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
