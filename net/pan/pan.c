#include "pan.h"
#include "a2dp_audio.h"
#include "net/ssh/config.h"
#include "pios/service.h"
#include "pan_repo.h"
#include "bnep_lwip.h"
#include "btstack_event.h"
#include "btstack_memory.h"
#include "btstack_run_loop_embedded.h"
#include "classic/bnep.h"
#include "classic/btstack_link_key_db_memory.h"
#include "crypto/monocypher.h"
#include "drivers/bluetooth/mailbox.h"
#include "hci.h"
#include "hci_cmd.h"
#include "l2cap.h"
#include "lwip/dhcp.h"
#include "lwip/init.h"
#include "pios.h"
#include "pios/proc.h"
#include "pios/storage.h"
#include "pios/sysconfig.h"
#include "syscode.h"
#include <stdio.h>
#include <string.h>

static bd_addr_t nap;
static uint8_t seed[32];
static uint64_t counter;
void pan_seed(const uint8_t *secret) { memcpy(seed, secret, sizeof seed); }


static int working, connected, connecting, auth_failed;
static unsigned retry, attempt_started, backoff_ms = 10000;
static const char *state = "off";
static char last_error[32];
static int restored_bond, failed_this_attempt, bonded;
static char legacy_pin[7]; /* BTstack retains the pointer until the HCI command is sent. */
static void status(const char *s)
{
    state = s;
    klog("pan", "state", s);
}
uint32_t hal_time_ms(void) { return sys_timer_ms(); }
uint32_t sys_now(void) { return platform == VITA_BOARD ? sys_timer_ms() : uptime_ms; }
/* The cooperative loop is the sole owner. The timer IRQ never runs BTstack. */
void hal_cpu_disable_irqs(void) {}
void hal_cpu_enable_irqs(void) {}
void hal_cpu_enable_irqs_and_sleep(void) {}

int pan_entropy(unsigned char *dst, unsigned n)
{
    static const uint8_t nonce[8] = {0};
    counter = crypto_chacha20_djb(dst, NULL, n, seed, nonce, counter);
    return 0;
}
uint32_t pan_random(void)
{
    uint32_t v;
    pan_entropy((void *)&v, sizeof v);
    return v;
}
static void (*receive_packet)(uint8_t, uint8_t *, uint16_t);
static void register_rx(void (*cb)(uint8_t, uint8_t *, uint16_t)) { receive_packet = cb; }
static int noop(void) { return 0; }
#include "mail_irq.h"
int pan_mail_irq(void) { return mail_ack(); }

static void mail_snapshot(void)
{
    if (!armed) return;
    char line[80];
    snprintf(line, sizeof line, "post=%u done=%u rx=%u nocp=%u", sent, last_done, last_rx, last_nocp);
    klog("bt", "times", line);
    snprintf(line, sizeof line, "irq29=%u irq30=%u stray=%u late=%u", rx_irqs, tx_irqs, unexpected_tx, tx_late);
    klog("bt", "irq", line);
    snprintf(line, sizeof line, "tx=%u rx=%u signal=%x intc=%x", BT_TX_SIZE, BT_RX_SIZE,
             BT_SIGNAL, BT_MMIO(0x80000000u));
    klog("bt", "regs", line);
    snprintf(line, sizeof line, "btpa=%x led=%x", adi_read(0x8200146c), adi_read(0x8200153c));
    klog("bt", "power", line);
}
static unsigned tx_max, oversize;
static int available(uint8_t type)
{
    (void)type;
    return !busy;
}
static int send_packet(uint8_t type, uint8_t *data, int n)
{
    uint8_t frame[284];
    if (n > 283) { oversize++; return -1; }
    if (busy || n < 0)
        return -1;
    if ((unsigned)n+1 > tx_max) tx_max = n+1;
    frame[0] = type;
    memcpy(frame + 1, data, n);
    mail_post(frame, n + 1);
    return 0;
}
static const hci_transport_t transport = {.name = "SC6531E",
                                          .open = noop,
                                          .close = noop,
                                          .register_packet_handler = register_rx,
                                          .can_send_packet_now = available,
                                          .send_packet = send_packet};

/* SVC runs with IRQ masked. The sole CPU can also capture from its
 * timer trap while a user process is running. No callbacks, allocation
 * or BTstack code here. Leave a full hardware slot untouched on pressure. */
static unsigned rx_begin(void)
{
    if (!rx_pending) return 0;
    unsigned size = BT_RX_SIZE;
    if (!size || size > 500) return 0;
    rx_pending = 0;
    return size;
}
#include "sum.inc"
#include "rx.h"
void pan_rx_capture(void) { mail_ack(); rx_capture(); }
int pan_rx_pending(void) { return rx_count || tx_completed; }

static unsigned frame_sum;
static int incomplete;

static void add_chunk(const uint8_t *bytes, unsigned n, unsigned slot_sum,
                      unsigned first, unsigned count, unsigned pos)
{
    if (!enabled() || slot_sum == UNTAGGED) {
        incomplete = 1;
        return;
    }
    if (incomplete) return;
    unsigned part = count == n ? slot_sum : sum16(bytes+first,count);
    frame_sum = fold(frame_sum + align_sum(part,pos));
}

/* Both paths share the partial record, including across mode changes.
 * Scan only the type and length bytes before copying a contiguous run. */
static void parse_mail(const uint8_t *bytes, unsigned n, unsigned slot_sum, unsigned hint)
{
    static _Alignas(4) uint8_t frame[1703 + HCI_INCOMING_PRE_BUFFER_SIZE];
    static unsigned used, need, prefix;
    uint8_t *p = frame + ((HCI_INCOMING_PRE_BUFFER_SIZE + 3) & ~3u);
    unsigned first = 0, i = 0, t = DOWN;
    int block = 1;
    while (i < n) {
        if (!used && bytes[i] != 2 && bytes[i] != 4) {
            first = ++i;
            continue;
        }
        if (!used) prefix = i ? 0 : hint;
        if (block) {
            unsigned header = (used ? p[0] : bytes[i]) == 4 ? 3 : 5;
            unsigned take = n-i;
            if (!need && used+take >= header) {
                /* Length can straddle slots. Read from either side without
                 * splitting the aligned payload copy at the header. */
                unsigned k = header-1;
                unsigned last = bytes[i+k-used];
                if (header == 3) need = 3+last;
                else {
                    unsigned lo = used == 4 ? p[3] : bytes[i+3-used];
                    need = 5 + lo + 256u*last;
                }
            }
            if (need && take > need-used) take = need-used;
            if (need <= 1700) memcpy(p+used, bytes+i, take);
            used += take;
            i += take;
        } else {
            uint8_t c = bytes[i++];
            if (used < 1700) p[used] = c;
            used++;
            if (used == 3 && p[0] == 4) need = 3+c;
            if (used == 5 && p[0] == 2) need = 5+p[3]+256u*c;
        }
        if (need != used) continue;
        unsigned count = i-first;
        if (enabled() && need <= 1700) {
            add_chunk(bytes,n,slot_sum,first,count,used-count);
            offer(p,need,incomplete ? UNTAGGED : frame_sum, prefix);
        } else candidate.left = candidate.active = 0;
        frame_sum = incomplete = 0;
        first = i;
        /* Limit outgoing ACL fragments to the physical mailbox. */
        if (need == 14 && p[0] == 4 && p[1] == 14 && p[4] == 5 && p[5] == 16 && !p[6] &&
            (p[8] || p[7] > 240)) {
            p[7] = 240;
            p[8] = 0;
        }
        if (need <= 1700 && p[0] == HCI_EVENT_PACKET && p[1] == HCI_EVENT_NUMBER_OF_COMPLETED_PACKETS)
            last_nocp = sys_now();
        meter.parse += t - DOWN;
        if (need <= 1700)
            receive_packet(p[0], p + 1, need - 1);
        t = DOWN;
        candidate.active = 0;
        used = need = 0;
    }
    if (first < n) {
        unsigned count = n-first;
        add_chunk(bytes,n,slot_sum,first,count,used-count);
    }
    meter.parse += t - DOWN;
}

/* The controller has one shared receive slot. Release it before entering
 * protocol callbacks so it can already fill the next fragment. Drain only
 * ready slots, with both work and elapsed-time bounds, never a spin wait. */
/* Retain the current and previous 5 s service windows without polling
 * from SSH. A disconnect reports both, even at a window boundary. */
static unsigned mail_last, mail_since, mail_peak, mail_prior, mail_tx;
static void mailbox(void)
{
    unsigned start = sys_now();
    if (online) {
        if (start - mail_last > mail_peak) mail_peak = start - mail_last;
        mail_last = start;
        if (start - mail_since >= 5000) {
            mail_prior = mail_peak;
            mail_peak = 0;
            mail_since = start;
            mail_tx = tx_late;
        }
    }
    for (unsigned batch = 0; batch < RX_DEPTH; ++batch) {
        pan_rx_capture();
        if (!rx_count) break;
        struct rx_slot *slot = rx_queue + rx_head;
        parse_mail(slot->bytes, slot->size, slot->sum, slot->hint);
        rx_pop();
        if (sys_now() - start >= 2) break;
    }
    if (busy && !tx_completed && !warned && sys_now() - sent >= 2000u) {
        warned = 1;
        klog("bt", "TX pending", "waiting for IRQ30");
        mail_snapshot();
    }
    if (mail_retire()) {
        uint8_t done[] = {HCI_EVENT_TRANSPORT_PACKET_SENT, 0};
        receive_packet(HCI_EVENT_PACKET, done, sizeof done);
    }
}

static const struct sysconfig *pan_paths;
static int ensure_dir(const char *);
static int prepare_pan_dirs(const struct sysconfig *paths)
{
    return paths && paths == sysconfig_read() && ensure_dir("1:/etc") &&
           (paths->version == 2 || ensure_dir("1:/etc/bluetooth"));
}
#include "bonds.h"

static int selected;
#include "fallback.h"

static void failed(const char *stage, unsigned code, int authentication)
{
    if (authentication)
        auth_failed = 1;
    /* GAP, HCI and BNEP can report the same failure in succession. */
    if (failed_this_attempt)
        return;
    failed_this_attempt = 1;
    if (!connected && can_rotate()) fallback_next=1;
    backoff_ms = backoff_ms >= 60000 ? 120000 : backoff_ms * 2;
    retry = sys_now() + backoff_ms;
    snprintf(last_error, sizeof last_error, "%s 0x%02x", stage, code);
    klog("pan", "failure", last_error);
    status(authentication ? "auth failed" : "NAP refused");
    if (!fallback_active && authentication && restored_bond &&
        (code == ERROR_CODE_AUTHENTICATION_FAILURE || code == ERROR_CODE_PIN_OR_KEY_MISSING)) {
        /* Retry without the rejected cached key. Keep the card copy until a new bond works. */
        gap_drop_link_key_for_bd_addr(nap);
        restored_bond = bonded = 0;
        klog("pan","action","BT retry: new pairing");
    }
}

/* SVC only copies an action. Execute radio and filesystem work from pan_poll. */
enum { MAX_PEERS = 24 };
static struct peer {
    bd_addr_t addr;
    char name[25];
    int rssi;
} peers[MAX_PEERS];
static unsigned peer_count, pending_op, pending_index;
static int scanning, pairing, paused, overflow;

/* Six Classic inquiry units take 7.68 s. Allow controller scheduling slack. */
enum { SCAN_UNITS = 6, SCAN_TIMEOUT_MS = 11000 };
static uint32_t scan_started;
static int scan_accepted;
enum scan_phase { INQUIRY_SENT, WAIT_IDLE, WAIT_MODE, WAIT_BASIC };
static enum scan_phase scan_phase;
static unsigned scan_retry_at;
static int scan_basic, restore_eir;

static int acl_present(void)
{
    btstack_linked_list_iterator_t it;
    hci_connections_get_iterator(&it);
    return btstack_linked_list_iterator_has_next(&it);
}
static char scan_result[32];

static void scan_end(const char *reason, unsigned error)
{
    scanning = 0;
    if (error)
        snprintf(scan_result, sizeof scan_result, "BT %s 0x%02x", reason, error);
    else if (reason)
        snprintf(scan_result, sizeof scan_result, "BT %s", reason);
    else
        snprintf(scan_result, sizeof scan_result, "BT %u%s found: bt list", peer_count,
                 overflow ? "+" : "");
    klog("pan", "scan", scan_result);
}

/* Stop can synchronously emit a completion. Publish the reason first. */
static void scan_stop(const char *reason)
{
    scan_end(reason, 0);
    if (scan_phase != INQUIRY_SENT)
        return;
    int rc = gap_inquiry_stop();
    if (rc)
        klog("pan", "scan", "cancel not accepted");
}

__attribute__((noinline, used)) static void scan_tick(uint32_t now)
{
    if (!scanning) {
        if (restore_eir && working && hci_can_send_command_packet_now()) {
            restore_eir = 0;
            if (hci_send_cmd(&hci_write_inquiry_mode, INQUIRY_MODE_RSSI_AND_EIR))
                klog("pan", "scan", "EIR restore failed");
        }
        return;
    }
    unsigned elapsed = now - scan_started;
    if (elapsed >= SCAN_TIMEOUT_MS) {
        scan_stop(scan_phase != INQUIRY_SENT ? "scan radio busy" :
                  scan_accepted ? "scan timeout" : "scan no HCI status");
        return;
    }
    if (scan_phase == INQUIRY_SENT || scan_phase == WAIT_MODE ||
        (int32_t)(now - scan_retry_at) < 0 || !working)
        return;
    /* PAN teardown may precede the actual HCI disconnection. */
    if (connected || connecting || acl_present())
        return;
    if (!hci_can_send_command_packet_now())
        return;
    if (scan_phase == WAIT_IDLE && scan_basic) {
        scan_phase = WAIT_MODE;
        restore_eir = 1;
        int rc = hci_send_cmd(&hci_write_inquiry_mode, INQUIRY_MODE_STANDARD);
        if (rc)
            scan_end("basic mode", rc);
        return;
    }
    if (elapsed >= SCAN_TIMEOUT_MS - 1800) {
        scan_end("scan radio busy", 0);
        return;
    }
    unsigned units = (SCAN_TIMEOUT_MS - elapsed - 500) / 1280;
    unsigned max_units = scan_basic ? 4 : SCAN_UNITS;
    scan_phase = INQUIRY_SENT;
    klog("pan", "scan", "ACL idle");
    int rc = gap_inquiry_start(units < max_units ? units : max_units);
    if (rc)
        scan_end("scan start", rc);
}

#include "tx.h"
#include "radio.h"
static void address(char *out, const uint8_t *a)
{
    snprintf(out, 18, "%02x:%02x:%02x:%02x:%02x:%02x", a[0], a[1], a[2], a[3], a[4], a[5]);
}

static void discovered(uint8_t *p, unsigned len)
{
    if (!scanning || len < 27)
        return;
    bd_addr_t addr;
    gap_event_inquiry_result_get_bd_addr(p, addr);
    unsigned i = 0;
    while (i < peer_count && memcmp(peers[i].addr, addr, 6))
        ++i;
    if (i == MAX_PEERS) {
        overflow = 1;
        return;
    }
    struct peer *d = &peers[i];
    if (i == peer_count) {
        ++peer_count;
        memset(d, 0, sizeof *d);
        memcpy(d->addr, addr, 6);
        d->rssi = 128;
    }
    if (gap_event_inquiry_result_get_rssi_available(p))
        d->rssi = gap_event_inquiry_result_get_rssi(p);
    if (!gap_event_inquiry_result_get_name_available(p))
        return;
    unsigned n = gap_event_inquiry_result_get_name_len(p);
    if (27 + n > len)
        return;
    if (n >= sizeof d->name)
        n = sizeof d->name - 1;
    const uint8_t *name = gap_event_inquiry_result_get_name(p);
    for (unsigned j = 0; j < n; j++)
        d->name[j] = name[j] >= 32 && name[j] < 127 ? name[j] : '?';
    d->name[n] = 0;
}

int pan_control(unsigned op, unsigned index, char *out)
{
    char mac[18];
    switch (op) {
    case BT_OP_FALLBACK:
        snprintf(out, MSG, "%s%s", fallback_enabled ? "On" : "Off",
                 fallback_error ? " (SD error)" : fallback_active ? " (alternate)" : "");
        return 0;
    case BT_OP_FALLBACK_SET:
        if (index>1) return -EINVAL_;
        break;
    case BT_OP_AUDIO_ON:
    case BT_OP_AUDIO_OFF:
    case BT_OP_AUDIO_STATUS:
        return bt_audio_control(op,working && selected && bonded && !scanning && !pairing && !connecting && !pending_op,out);
    case BT_OP_STATUS:
        pan_info(out);
        if (!scanning && *scan_result && strlen(out) + strlen(scan_result) + 2 <= MSG) {
            strcat(out, "\n");
            strcat(out, scan_result);
        }
        return 0;
    case BT_OP_RADIO:
        if (!connected || (!link_sample.rounds && !*link_sample.report)) return -ENETDOWN_;
        radio_report(out);
        return 0;
    case BT_OP_CM4:
        snprintf(out,MSG,"CM4 link=%u control=%u errors=%u\nlease=%u fallback=%u rx=%u tx=%u\nloss=%u timeout=%u\ndelayed=%u peak_ms=%u",
                 link_generation,ctrl_count,ctrl_errors,bound,stack_fenced,frame_rx,frame_tx,stack_drop,expired,delayed_replies,peak_ms);
        return 0;
    case BT_OP_HWREGS:
        if (!armed) return -ENETDOWN_;
        snprintf(out, MSG, "SMC 50=%x 54=%x\n58=%x 5c=%x\nAHB b4=%x c4=%x\nCLK 4c=%x 2c=%x 30=%x\nAPB a8=%x\nPA=%x LED=%x",
                 BT_MMIO(0x20000050u), BT_MMIO(0x20000054u), BT_MMIO(0x20000058u),
                 BT_MMIO(0x2000005cu), BT_MMIO(0x205000b4u), BT_MMIO(0x205000c4u),
                 BT_MMIO(0x8b00004cu), BT_MMIO(0x8d20002cu), BT_MMIO(0x8d200030u),
                 BT_MMIO(0x8b0000a8u), adi_read(0x8200146c), adi_read(0x8200153c));
        return 0;
    case BT_OP_REGS:
        if (!armed) return -ENETDOWN_;
        report_rx(out);
        return 0;
    case BT_OP_STATS:
        tx_stats(out);
        unsigned used = strlen(out);
        snprintf(out + used, MSG - used, "\nRX %uB %u slots peak %u\nms lcd %u usr %u\nirq30 %u late %u merge %u",
                 rx_bytes, rx_slots, rx_peak, lcd_busy_ms, user_dispatch_ms, tx_irqs, tx_late, merged);
        return 0;
    case BT_OP_PAIRED: {
        if (!index) {
            if (!selected) { strcpy(out, "No selected device"); return 0; }
            address(mac, nap);
            snprintf(out, MSG, "%s %s", bonded ? "Paired" : "Target", mac);
            return 0;
        }
        struct bond *b = bonds;
        while (b && --index) b = b->next;
        if (!b) return -ENOENT_;
        address(mac, b->addr);
        snprintf(out, MSG, "P%u %s%s", b->id, mac,
                 selected && !memcmp(b->addr, nap, 6) ? " *" : "");
        return 0;
    }
    case BT_OP_SAVED_CONNECT:
    case BT_OP_SAVED_FORGET:
        if (!bond_find(NULL, index)) return -ENOENT_;
        if (connected || connecting || bt_audio_active()) return -EBUSY_;
        break;
    case BT_OP_LIST: {
        if (!index || index > peer_count)
            return -ENOENT_;
        struct peer *d = &peers[index - 1];
        char signal[20] = "";
        if (d->rssi != 128)
            snprintf(signal, sizeof signal, " %d dBm", d->rssi);
        address(mac, d->addr);
        snprintf(out, MSG, "%u %s%s%s%s", index, mac,
                 selected && !memcmp(d->addr, nap, 6) ? " *" : "", signal, *d->name ? " " : "");
        strcat(out, d->name);
        return 0;
    }
    case BT_OP_PAIR:
    case BT_OP_CONNECT:
        if (!index || index > peer_count)
            return -ENOENT_;
        if (connected || connecting || bt_audio_active())
            return -EBUSY_;
        break;
    case BT_OP_RESUME:
    case BT_OP_RECONNECT:
        if (!selected)
            return -ENOENT_;
        if (connected || connecting)
            return -EBUSY_;
        break;
    case BT_OP_FORGET:
        if (connected || connecting || bt_audio_active())
            return -EBUSY_;
        break;
    case BT_OP_SCAN_STOP:
        if (pending_op == BT_OP_SCAN)
            pending_op = 0;
        if (!scanning) {
            strcpy(out, "Scan stopped");
            return 0;
        }
        if (pending_op)
            return -EBUSY_;
        pending_op = op;
        strcpy(out, "Stopping scan");
        return 0;
    case BT_OP_SCAN:
        if (((connected || connecting) && !paused) || bt_audio_active())
            return -EBUSY_;
        break;
    case BT_OP_PAUSE:
        break;
    default:
        return -EINVAL_;
    }
    if (pending_op || scanning || pairing)
        return -EBUSY_;
    if (!working)
        return -ENETDOWN_;
    pending_index = index;
    pending_op = op;
    strcpy(out, op == BT_OP_SCAN ? "Scanning 8s: bt list" : "Requested");
    return 0;
}

static void remember_target(void)
{
    uint8_t old[6];
    if (fat_read_record(NAP_FILE, old, 6) == 6 && !memcmp(old, nap, 6))
        return;
    if (!prepare_pan_dirs(pan_paths) ||
        !replace_record(NAP_FILE, pan_paths->target_tmp, pan_paths->target_bak, nap, 6)) {
        klog("pan","action","BT target not saved");
        klog("pan", "nap.mac", "write error");
    }
}

static void manage(void)
{
    unsigned op = pending_op;
    if (!op)
        return;
    pending_op = 0;
    int rc;
    if (op == BT_OP_FALLBACK_SET) {
        fallback_set(pending_index);
        return;
    }
    if (op == BT_OP_SCAN_STOP) {
        if (scanning)
            scan_stop("scan stopped");
        return;
    }
    if (op == BT_OP_SCAN) {
        scan_started = sys_now();
        scan_accepted = scan_basic = 0;
        scan_phase = WAIT_IDLE;
        scan_retry_at = scan_started;
        scanning = 1;
        peer_count = overflow = 0;
        scan_result[0] = 0;
        klog("pan", "scan", "requested");
        return;
    }
    if (op == BT_OP_PAUSE) {
        char reply[MSG];
        bt_audio_control(BT_OP_AUDIO_OFF,0,reply);
        paused = 1;
        if (connected)
            bnep_disconnect(nap);
        hci_connection_t *c = hci_connection_for_bd_addr_and_type(nap, BD_ADDR_TYPE_ACL);
        if (c && c->con_handle != HCI_CON_HANDLE_INVALID)
            gap_disconnect(c->con_handle);
        status("paused");
        return;
    }
    struct bond *saved = NULL;
    if (op == BT_OP_SAVED_CONNECT || op == BT_OP_SAVED_FORGET) {
        saved = bond_find(NULL, pending_index);
        if (!saved) { klog("pan","action","BT unknown device"); return; }
    }
    if (op == BT_OP_FORGET || op == BT_OP_SAVED_FORGET) {
        bd_addr_t addr, target;
        if (sysconfig_read()!=pan_paths) { klog("pan","forget","card layout changed"); return; }
        memcpy(addr, saved ? saved->addr : nap, 6);
        if (fat_read_record(NAP_FILE, target, 6) == 6 && !memcmp(target, addr, 6) &&
            (!remove_file(pan_paths->target_bak) || !remove_file(NAP_FILE))) {
            klog("pan","action","BT target: SD error");
            return;
        }
        if (!bond_forget(addr)) { klog("pan","action","BT forget: SD error"); return; }
        if (!memcmp(preferred,addr,6)) {
            memset(preferred,0,6);
            fallback_active=fallback_next=prefer_next=0;
        }
        gap_drop_link_key_for_bd_addr(addr);
        if (!memcmp(nap, addr, 6)) {
            paused = 1;
            memset(nap, 0, 6);
            selected = bonded = restored_bond = 0;
            status("no target");
        }
        klog("pan","action","BT device forgotten");
        return;
    }
    if (op == BT_OP_PAIR || op == BT_OP_CONNECT || op == BT_OP_SAVED_CONNECT) {
        const uint8_t *target = saved ? saved->addr : peers[pending_index - 1].addr;
        if (!selected || memcmp(nap, target, 6) || (saved && !bonded)) {
            if (selected) gap_drop_link_key_for_bd_addr(nap);
            memcpy(nap, target, 6);
            bond_load();
        }
        selected = 1;
        fallback_next=fallback_active=prefer_next=0;
        memcpy(preferred,nap,6);
        if (saved && !bonded) {
            paused = 1;
            status("bond unavailable");
            klog("pan","action","BT key read failed");
            return;
        }
        if (op == BT_OP_PAIR && bonded) {
            paused = 1;
            status("paired");
            klog("pan","action","BT already paired");
            return;
        }
    }
    fallback_next=0;
    if (fallback_active) prefer_next=1;
    auth_failed = failed_this_attempt = 0;
    backoff_ms = 10000;
    retry = sys_now();
    paused = op == BT_OP_PAIR;
    if (paused) {
        pairing = 1;
        bonded = restored_bond = 0;
        status("pairing");
        rc = gap_dedicated_bonding(nap, 0);
        if (rc) {
            pairing = 0;
            failed("BT bond", rc, 1);
        }
    }
}

static void event(uint8_t type, uint16_t cid, uint8_t *p, uint16_t len)
{
    (void)cid;
    if (type != HCI_EVENT_PACKET || len < 2 || len < 2u + p[1])
        return;
    bd_addr_t addr;
    struct netif *nic = bnep_lwip_get_interface();
    if (connected) radio_event(p);
    switch (p[0]) {
    case HCI_EVENT_MODE_CHANGE:
        /* A peer's requested low-power mode may be rejected. Record the
         * controller's result, including transitions before BNEP opens. */
        if (p[1] == 6) {
            char line[64];
            snprintf(line, sizeof line, "handle=%u status=0x%02x mode=%u slots=%u",
                     (unsigned)hci_event_mode_change_get_handle(p),
                     hci_event_mode_change_get_status(p),
                     hci_event_mode_change_get_mode(p),
                     (unsigned)hci_event_mode_change_get_interval(p));
            klog("bt", "mode", line);
        }
        break;
    case HCI_EVENT_LINK_SUPERVISION_TIMEOUT_CHANGED:
        if (connected && p[1] == 4 && little_endian_read_16(p, 2) == link_sample.handle) {
            char line[32];
            snprintf(line, sizeof line, "slots=%u", (unsigned)little_endian_read_16(p, 4));
            klog("bt", "supervision", line);
        }
        break;
    case HCI_EVENT_DISCONNECTION_COMPLETE:
        if (len == 6 && p[1] == 4) {
            char line[64];
            snprintf(line, sizeof line, "status=0x%02x handle=%u reason=0x%02x",
                     p[2], (unsigned)p[3] | ((unsigned)p[4] << 8), p[5]);
            klog("bt", "disconnect", line);
            mail_snapshot();
            if (online) {
                snprintf(line, sizeof line, "gap=%u prev=%u ms rx=%u/%u late=%u",
                         mail_peak, mail_prior, rx_count, RX_DEPTH, tx_late - mail_tx);
                klog("bt", "mailbox", line);
            }
        }
        break;
    case GAP_EVENT_INQUIRY_RESULT:
        discovered(p, 2u + p[1]);
        break;
    case HCI_EVENT_COMMAND_COMPLETE:
        if (p[1] >= 4 && hci_event_command_complete_get_command_opcode(p) ==
                              HCI_OPCODE_HCI_WRITE_INQUIRY_MODE) {
            if (scanning && scan_phase == WAIT_MODE) {
                scan_phase = WAIT_BASIC;
                klog("pan", "scan", p[5] ? "basic mode refused" : "basic mode enabled");
            } else if (p[5]) {
                klog("pan", "scan", "inquiry mode refused");
            }
        }
        break;
    case HCI_EVENT_COMMAND_STATUS:
        if (p[1] >= 4 && hci_event_command_status_get_command_opcode(p) == HCI_OPCODE_HCI_INQUIRY) {
            unsigned code = hci_event_command_status_get_status(p);
            if (!scanning) {
                if (!code)
                    gap_inquiry_stop(); /* late acceptance after local cancellation */
            } else if (scan_phase != INQUIRY_SENT) {
                break;
            } else if (code == ERROR_CODE_COMMAND_DISALLOWED && connected) {
                scan_end("0x0c: bt disconnect", 0);
            } else if (code == ERROR_CODE_COMMAND_DISALLOWED && !scan_basic) {
                scan_basic = 1;
                scan_phase = WAIT_IDLE;
                scan_retry_at = sys_now() + 750;
                klog("pan", "scan", "0x0c retry basic");
            } else if (code) {
                scan_end("scan rejected", code);
            } else {
                scan_accepted = 1;
                klog("pan", "scan", "HCI accepted");
            }
        }
        break;
    case GAP_EVENT_INQUIRY_COMPLETE:
        if (scanning && scan_phase == INQUIRY_SENT && p[1] >= 1)
            scan_end(p[2] ? "scan error" : NULL, p[2]);
        break;
    case GAP_EVENT_DEDICATED_BONDING_COMPLETED:
        if (!pairing || len < 9)
            break;
        gap_event_dedicated_bonding_completed_get_address(p, addr);
        if (memcmp(nap, addr, 6))
            break;
        pairing = 0;
        if (p[2])
            failed("BT bond", p[2], 1);
        else {
            save_bond();
            status("paired");
        }
        break;

    case BTSTACK_EVENT_STATE:
        if (len < 3)
            break;
        working = btstack_event_state_get_state(p) == HCI_STATE_WORKING;
        if (btstack_event_state_get_state(p) == HCI_STATE_OFF) {
            pairing = connecting = connected = 0;
            tx_reset(0);
            status("off");
        }
        if (working) {
            auth_failed = 0;
            backoff_ms = 10000;
            retry = sys_now() + 1500;
            status("ready");
        }
        break;
    case HCI_EVENT_PIN_CODE_REQUEST: {
        if (len < 8)
            break;
        hci_event_pin_code_request_get_bd_addr(p, addr);
        if (fallback_active || memcmp(addr, nap, 6)) {
            gap_pin_code_negative(addr);
            break;
        }
        char line[26];
        snprintf(legacy_pin, sizeof legacy_pin, "%u", 100000u + pan_random() % 900000u);
        int rc = gap_pin_code_response(addr, legacy_pin);
        if (rc) {
            failed("PIN reply", rc, 1);
            break;
        }
        status("PIN requested");
        snprintf(line, sizeof line, "BT enter PIN %s", legacy_pin);
        output(line);
        break;
    }
    case HCI_EVENT_USER_CONFIRMATION_REQUEST: {
        if (len < 12)
            break;
        hci_event_user_confirmation_request_get_bd_addr(p, addr);
        if (fallback_active || memcmp(addr, nap, 6)) {
            gap_ssp_confirmation_negative(addr);
            break;
        }
        int rc = gap_ssp_confirmation_response(addr);
        if (rc) {
            failed("SSP reply", rc, 1);
            break;
        }
        status("SSP confirmation");
        output("BT accept on phone");
        break;
    }
    case HCI_EVENT_AUTHENTICATION_COMPLETE: {
        if (len < 5)
            break;
        uint8_t st = hci_event_authentication_complete_get_status(p);
        if (st)
            failed("BT auth", st, 1);
        else {
            auth_failed = 0;
            backoff_ms = 10000;
            save_bond();
            status("auth ok");
        }
        break;
    }
    case GAP_EVENT_PAIRING_COMPLETE: {
        if (len < 11)
            break;
        gap_event_pairing_complete_get_bd_addr(p, addr);
        if (memcmp(addr, nap, 6))
            break;
        uint8_t st = gap_event_pairing_complete_get_status(p);
        if (st)
            failed("BT pairing", st, 1);
        else {
            auth_failed = 0;
            backoff_ms = 10000;
            save_bond();
            status("paired");
        }
        break;
    }
    case BNEP_EVENT_CHANNEL_TIMEOUT:
        connecting = 0;
        if (!failed_this_attempt) {
            retry = sys_now() + backoff_ms;
            if (can_rotate()) fallback_next=1;
            status("NAP timeout");
            strcpy(last_error, "BT NAP timeout");
        }
        break;
    case BNEP_EVENT_CHANNEL_OPENED: {
        if (len < 3)
            break;
        unsigned result = bnep_event_channel_opened_get_status(p);
        int page_timeout = connecting && !failed_this_attempt && !auth_failed &&
                           result == ERROR_CODE_PAGE_TIMEOUT;
        connecting = 0;
        if (!result) {
            if (paused) {
                bnep_disconnect(nap);
                break;
            }
            if (p[1] < 9 || bnep_event_channel_opened_get_mtu(p) < 68) {
                bnep_disconnect(nap);
                failed("BT invalid MTU", 0, 0);
                break;
            }
            /* The event gives the peer's IP payload limit after BNEP overhead. */
            uint16_t mtu = bnep_event_channel_opened_get_mtu(p);
            nic->mtu = mtu < 1500 ? mtu : 1500;
            connected = 1;
            hci_connection_t *link = hci_connection_for_bd_addr_and_type(nap, BD_ADDR_TYPE_ACL);
            if (link && link->con_handle != HCI_CON_HANDLE_INVALID)
                radio_begin(link->con_handle);
            else memset(&link_sample, 0, sizeof link_sample);
            tx_reset(bnep_event_channel_opened_get_bnep_cid(p));
            fallback_next=0;
            if (!fallback_active) remember_target();
            auth_failed = 0;
            backoff_ms = 10000;
            save_bond();
            handoff=lease_safe=0;
            launched=sys_now();
            lease_start=launched;
            awaiting_lease=1;
            if (!ctrl_cid) stack_fenced=1;
            if (platform==VITA_BOARD && !stack_fenced) status("CM4 DHCP");
            else status(dhcp_start(nic) == ERR_OK ? "DHCP" : "DHCP failed");
        } else {
            failed("BT NAP", result, 0);
            if (page_timeout) {
                /* A page timeout already consumed part of the retry period.
                 * Space attempts start-to-start without bypassing backoff
                 * on immediate refusals or authentication errors. */
                unsigned now = sys_now();
                unsigned elapsed = now - attempt_started;
                retry = elapsed >= backoff_ms ? now : attempt_started + backoff_ms;
                status("page timeout");
            }
        }
        break;
    }
    case BNEP_EVENT_CHANNEL_CLOSED:
        tx_reset(0);
        handoff=lease_safe=0;
        cm4_closed(ctrl_cid);
        dhcp_stop(nic);
        netif_set_addr(nic, IP4_ADDR_ANY4, IP4_ADDR_ANY4, IP4_ADDR_ANY4);
        awaiting_lease=0;
        if (connected && fallback_active && !fallback_next) prefer_next=1;
        connected = connecting = 0;
        retry = sys_now() + (auth_failed ? backoff_ms : 5000);
        status("disconnected");
        break;
    }
}
static int pan_controller_init(void)
{
    pan_paths = sysconfig_read();
    if (!pan_paths) { klog("pan", "card layout", "missing or unfinished"); return 0; }
    FILINFO info;
    if (f_stat(NAP_FILE, &info) == FR_NO_FILE)
        f_rename(pan_paths->target_bak, NAP_FILE);
    selected = fat_read_record(NAP_FILE, nap, 6) == 6 && memcmp(nap, (uint8_t[6]){0}, 6);
    paused = !selected;
    btstack_memory_init();
    btstack_run_loop_init(btstack_run_loop_embedded_get_instance());
    if (platform == VITA_BOARD) { meter_timer(); mail_enable(); }
    hci_init(&transport, NULL);
    hci_set_link_key_db(btstack_link_key_db_memory_instance());
    bond_init();
    fallback_init();
    if (selected) bond_load();
    return 1;
}

#ifdef PAN_TEST
/* Exercise the real store and BTstack cache without starting the radio. */
__attribute__((used, noinline, retain))
int loop_bond(unsigned op, uint8_t *data)
{
    if (op == 0) {
        fs_init();
        if (!pan_controller_init()) return -1;
        working = 1;
        return 0;
    }
    if (op == 1) {
        memcpy(peers[0].addr, data, 6);
        peer_count = 1;
        int rc = pan_control(BT_OP_CONNECT, 1, (char *)data + 32);
        if (rc) return rc;
        manage();
        gap_store_link_key_for_bd_addr(nap, data + 7, (link_key_type_t)data[6]);
        save_bond();
    }
    if (op == 2) manage();
    if (op == 4) {
        failed_this_attempt=0;
        failed("BT NAP",ERROR_CODE_PAGE_TIMEOUT,0);
        if (!fallback_prepare()) return 0;
    }
    if (op == 5 && !fallback_active) remember_target();
    if (op == 6) {
        awaiting_lease=1;
        lease_start=0xffffffe0u;
        if (lease_timed_out(lease_start+59999u,0)) return 0;
        if (!lease_timed_out(lease_start+60000u,0)) return 0;
        if (lease_timed_out(lease_start+60001u,0)) return 0;
        if (!fallback_prepare()) return 0;
    }
    link_key_type_t type;
    if (!gap_get_link_key_for_bd_addr(nap, data + 7, &type)) return 0;
    memcpy(data, nap, 6);
    data[6] = type;
    return 1;
}
#endif

static btstack_packet_callback_registration_t registration;
int pan_start(const uint8_t *secret)
{
    fs_init();
    pan_seed(secret);
    if (!pan_controller_init()) return 0;
    registration.callback = event;
    hci_add_event_handler(&registration);
    hci_set_inquiry_mode(INQUIRY_MODE_RSSI_AND_EIR);
    gap_ssp_set_io_capability(SSP_IO_CAPABILITY_NO_INPUT_NO_OUTPUT);
    gap_set_security_level(LEVEL_2);
    l2cap_init();
    bt_audio_init();
    lwip_init();
    bnep_init();
    bnep_lwip_init();
    bnep_lwip_get_interface()->input = bind_input;
    bnep_lwip_get_interface()->mtu = 1500;
    bnep_lwip_get_interface()->linkoutput = pan_output;
    netif_set_addr(bnep_lwip_get_interface(), IP4_ADDR_ANY4, IP4_ADDR_ANY4, IP4_ADDR_ANY4);
    bnep_lwip_register_packet_handler(event);
    return 1;
}

static enum service_state bluetooth_state(void)
{
    switch (hci_get_state()) {
    case HCI_STATE_OFF: return SERVICE_OFF;
    case HCI_STATE_WORKING: return SERVICE_ON;
    case HCI_STATE_INITIALIZING: return SERVICE_STARTING;
    default: return SERVICE_STOPPING;
    }
}

#include "drivers/media/radio.h"
static int bluetooth_power(int on)
{
    if(radio_busy()) return bluetooth_state()==(on ? SERVICE_ON : SERVICE_OFF);
    if (!on) {
        pending_op = 0;
        if (scanning) scan_stop("scan stopped");
        working = 0;
        restore_eir = 0;
    }
    status(on ? "power up" : "stopping");
    return hci_power_control(on ? HCI_POWER_ON : HCI_POWER_OFF) == 0;
}

struct service bluetooth_service = {
    .name = "bluetooth", .state = bluetooth_state, .power = bluetooth_power,
};

/* Deferred network work on the scheduler stack only. Consume packets
 * accumulated during other tasks before handing the CPU back to users. */
void pan_service_pending(void)
{
    pan_rx_capture();
    if (pan_rx_pending()) {
        mailbox();
        btstack_run_loop_embedded_execute_once();
        tx_poll();
    }
}

static void check_tx_progress(void)
{
    if (!working || !connected || paused) {
        tracking_tx = 0;
        return;
    }
    unsigned now = sys_now();
    enum tx_health health = tx_health_check(now);
    if (health == TX_OK) return;
    hci_connection_t *c = hci_connection_for_bd_addr_and_type(nap, BD_ADDR_TYPE_ACL);
    if (!c || c->con_handle == HCI_CON_HANDLE_INVALID) {
        tracking_tx = 0;
        klog("pan", "tx stalled", "no ACL");
        return;
    }
    char line[64];
    snprintf(line, sizeof line, "%u ms q=%u+%u busy=%u acl=%u free=%d rx=%u",
             now - blocked_since, fast.count, bulk.count, (unsigned)busy,
             (unsigned)c->num_packets_sent, hci_number_free_acl_slots_for_handle(c->con_handle),
             rx_count);
    klog("pan", "tx stalled", line);
    mail_snapshot();
}

__attribute__((noinline)) static void pan_stack_poll(void)
{
    struct netif *nic = netif_default;
    stack_tick(nic);
    if (stack_fenced) arm_dhcp(nic);
}

void pan_poll(void)
{
    mailbox();
    btstack_run_loop_embedded_execute_once();
    control_tick();
    manage();
    scan_tick(sys_now());
    bt_audio_poll(nap,working && selected && bonded && !scanning && !pairing,sys_now());
    if (working && selected && !paused && !scanning && !pairing && !connected && !connecting && !bt_audio_active() &&
        (int32_t)(sys_now() - retry) >= 0) {
        if (fallback_next || prefer_next) {
            hci_connection_t *old=hci_connection_for_bd_addr_and_type(nap,BD_ADDR_TYPE_ACL);
            if (old) {
                if (old->con_handle!=HCI_CON_HANDLE_INVALID) gap_disconnect(old->con_handle);
                retry=sys_now()+1000;
                return;
            }
            if (!fallback_prepare()) { retry=sys_now()+backoff_ms; return; }
        }
        attempt_started = sys_now();
        retry = attempt_started + backoff_ms;
        status(auth_failed ? "retry auth" : "connecting NAP");
        failed_this_attempt = 0;
        if (auth_failed)
            klog("pan","action","BT retry pairing");
        connecting = 1;
        int rc = bnep_lwip_connect(nap, 0x000f, 0x1115, 0x1116);
        if (rc) {
            connecting = 0;
            failed("BT connect", rc, 0);
        }
    }
    if (platform==VITA_BOARD && connected && !stack_fenced)
        pan_stack_poll();
    int up = connected && pan_lease_up(bnep_lwip_get_interface());
    if (connected && !paused && !bt_audio_active() && lease_timed_out(sys_now(),up)) {
        status("DHCP timeout");
        bnep_disconnect(nap);
    }
    if (up != online)
        status(up ? "lease acquired" : "no lease");
    if (up && !online) {
        mail_snapshot();
        mail_since = mail_last = sys_now();
        mail_prior = mail_peak = 0;
        mail_tx = tx_late;
        char ip[16];
        ip4addr_ntoa_r(netif_ip4_addr(netif_default), ip, sizeof ip);
        klog("pan","address",ip);
        last_error[0] = 0;
    }
    online = up;
    if (platform == VITA_BOARD) {
        lane_tick(up);

    }
    ip_requests(up);
    pan_repo_tick(up);
    tx_poll();
    check_tx_progress();
    if (connected && working && !paused) radio_poll();
}
void pan_info(char *out)
{
    if (scanning)
        snprintf(out, MSG, "Scan %s %us: %u found", scan_basic ? "basic" : scan_accepted ? "active" : "pending",
                 (unsigned)(sys_now() - scan_started) / 1000, peer_count);
    else if (!online)
        snprintf(out, MSG, "PAN %s%s%s", !selected && working ? "no target: bt scan" : state,
                 *last_error ? "\nLast: " : "", last_error);
    else {
        struct netif *nic = netif_default;
        char ip[16], gw[16];
        ip4addr_ntoa_r(netif_ip4_addr(nic), ip, sizeof ip);
        ip4addr_ntoa_r(netif_ip4_gw(nic), gw, sizeof gw);
        snprintf(out, MSG, "PAN %s\nGW %s\nMTU %u", ip, gw, nic->mtu);
    }
}

extern void board_off(void);
void abort(void)
{
    klog("pan", "fatal", "controller initialization");
    board_off();
    for (;;) {
    }
}

/* USB first boot. Never truncate existing card files. */
static int ensure_dir(const char *path)
{
    FILINFO info;
    FRESULT rc = f_stat(path, &info);
    if (rc == FR_NO_FILE)
        return f_mkdir(path) == FR_OK;
    return rc == FR_OK && (info.fattrib & AM_DIR);
}

/* Check *all* preexisting records before creating any. A conflicting USB
 * record must not change the peer or complete an incomplete SSH identity. */
static int agrees(const char *path,const uint8_t *data,unsigned size)
{
    FILINFO info;
    FRESULT rc=f_stat(path,&info);
    if (rc==FR_NO_FILE || rc==FR_NO_PATH) return 1;
    if (rc || (info.fattrib & AM_DIR)) return 0;
    uint8_t saved[121];
    int match=size<=sizeof saved && fat_read_record(path,saved,size)==(int)size &&
              !memcmp(saved,data,size);
    crypto_wipe(saved,sizeof saved);
    return match;
}

static int ensure_file(const char *path, const uint8_t *data, unsigned size)
{
    FIL file;
    FILINFO info;
    FRESULT rc = f_stat(path, &info);
    if (rc == FR_OK) return agrees(path,data,size);
    if (rc != FR_NO_FILE || f_open(&file, path, FA_CREATE_NEW | FA_WRITE))
        return 0;
    UINT n = 0;
    int ok = f_write(&file, data, size, &n) == FR_OK && n == size;
    if (f_close(&file) || !ok) {
        f_unlink(path);
        return 0;
    }
    return 1;
}

int pan_setup(const uint8_t *data)
{
    fs_init();
    const struct sysconfig *paths = sysconfig_read();
    if (memcmp(data, "PAN1", 4) || sd_swap_health() || !sysconfig_provision_ok(paths) ||
        !agrees(paths->target,data+4,6) || !agrees(paths->host,data+58,121) ||
        !agrees(paths->password,data+10,48) || !prepare_pan_dirs(paths) ||
        (paths->version == 3 && !ensure_dir("1:/etc/ssh")) ||
        !ensure_dir("1:/root") || !ensure_file(paths->target, data + 4, 6) ||
        !ensure_file(paths->host, data + 58, 121) ||
        !ensure_file(paths->password, data + 10, 48)) {
        klog("pan", "SD setup", "check card or existing credentials");
        return 0;
    }
    klog("pan", "SD setup", "ready");
    return 1;
}
