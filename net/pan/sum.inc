/* Diagnostic RX metadata. The controller publishes before the stock IRQ29. */
#define RX_MODE (*(volatile uint8_t *)0x30100329u)
#define RX_TAG (*(volatile uint16_t *)0x30100322u)
#define RX_SUM BT_MMIO(0x30100324u)
#define DOWN BT_MMIO(0x81000044u)
#include "lwip/inet_chksum.h"
#include "netif/ethernet.h"

#define UNTAGGED 0xffffffffu
static struct {
    unsigned mode, rate, calls, local, check, fast, mismatch, bad;
    unsigned octets, sum_ticks, prep_ticks, seen, parse;
} meter;
static struct {
    unsigned left, used, handle, pos, total, size, active;
    uint8_t prefix[40];
    struct pbuf *bound;
    const void *tcp;
} candidate;

static void meter_timer(void)
{
    BT_MMIO(0x8100004cu) = 8;
    BT_MMIO(0x81000040u) = 0xffffffffu;
    BT_MMIO(0x81000048u) = 0xc0;
    unsigned ms = sys_now();
    while (sys_now() == ms) {}
    ms = sys_now();
    unsigned a = DOWN;
    while (sys_now() - ms < 20) {}
    meter.rate = (a - DOWN) / (sys_now() - ms);
}

static unsigned sum16(const uint8_t *p, unsigned n)
{
    unsigned v = 0;
    while (n >= 2) {
        v += p[0] + 256u*p[1];
        p += 2;
        n -= 2;
    }
    return n ? v + *p : v;
}

static unsigned fold(unsigned x)
{
    x = (x & 65535) + (x >> 16);
    return (x & 65535) + (x >> 16);
}

static unsigned align_sum(unsigned v, unsigned offset)
{
    v = fold(v);
    return offset & 1 ? (v >> 8) + ((v & 255) << 8) : v;
}

static int enabled(void)
{
    return meter.mode && meter.mode != 3;
}

static unsigned classes[5], class_diff, missing;

static unsigned classify(const uint8_t *p, unsigned n)
{
    if (n < 32 || p[0] != 2 || (p[2]&48) != 32 || p[7]+256u*p[8] < 64)
        return 0;
    unsigned off;
    switch (p[9]) {
    case 0: off=24; break;
    case 2: off=12; break;
    case 3: case 4: off=18; break;
    default: return 0;
    }
    if (n < off+20 || p[off-2] != 8 || p[off-1] || p[off] != 0x45)
        return 0;
    if (fold(sum16(p+off,20)) != 65535) return 4;
    return p[off+9] == 6 ? 1 : p[off+9] == 1 ? 2 : 3;
}

/* v1 uses the lifetime of the single RX slot. No request queue. */
#define RX_ECHO (*(volatile uint8_t *)0x30100328u)
static unsigned rx_sequence, stale, used_hint, wraps;

static void advance_token(void)
{
    rx_sequence = (rx_sequence + 1) & 127;
    wraps += !rx_sequence;
    RX_MODE = enabled() ? 128 + rx_sequence : 0;
}

static unsigned read_result(const uint8_t *p, unsigned n, uint8_t *hint)
{
    unsigned t = DOWN, tag = RX_TAG, type = (tag >> 9) & 7;
    unsigned layout = tag >> 12, value = UNTAGGED;
    *hint = 0;
    if (enabled()) {
        if (RX_ECHO != 128 + rx_sequence || RX_MODE != 128 + rx_sequence) {
            stale++;
        } else if ((tag & 511) != n || type > 4 || layout > 3 ||
                   !!layout != !!type || (layout && n < 26 + 6*layout)) {
            missing++;
        } else {
            value = RX_SUM;
            classes[type]++;
            if (meter.mode == 1 && (type != classify(p,n) || value != sum16(p,n) ||
                (layout && layout != (p[9] == 0 ? 3 : p[9] == 2 ? 1 : 2)))) {
                class_diff++;
                value = UNTAGGED;
            } else if (type == 1) {
                *hint = 6 + 6*layout;
            }
        }
    }
    RX_TAG = 0;
    RX_ECHO = 0;
    if (enabled()) advance_token();
    meter.prep_ticks += t - DOWN;
    return value;
}

#include "rpc.inc"

static void report_rx(char *out)
{
    meter.mode = (meter.mode + 1) % 3;
    candidate.left = candidate.active = 0;
    advance_token();
    snprintf(out, MSG, "next=%u cmp=%u fast=%u diff=%u bad=%u local=%u\n"
             "tcp=%u ipbad=%u mismatch=%u\n"
             "err=%u stop=%u diffip=%u over=%u\n"
             "udp=%u reject=%u retry=%u drop=%u q=%u\n"
             "s=%u rx=%u tx=%u dns=%u loss=%u f=%u",
             meter.mode, meter.check, meter.fast, meter.mismatch, meter.bad, meter.local,
             classes[1], classes[4], class_diff, errors_icmp, expired, echo_diff, oversize,
             accepted_udp, rejected_udp, replay_udp, dropped_udp, high_udp,
             stack_data, frame_rx, frame_tx, resolves, stack_drop, stack_fenced);
}

/* Only the final ACL dispatch can offer a candidate to netif input. */
static void offer(const uint8_t *p, unsigned n, unsigned sum, unsigned hint)
{
    candidate.active = 0;
    if (n < 6 || p[0] != 2) return;
    unsigned handle = p[1] + 256u*(p[2] & 15);
    unsigned off = 5, skip = 0;
    if (sum == UNTAGGED) goto cancel;
    if ((p[2] & 0x30) == 0x20) {
        if (n < 52 || p[7]+256u*p[8] < 64) goto cancel;
        if (hint && ((hint == 12 && p[9] == 2) ||
                     (hint == 18 && (p[9] == 3 || p[9] == 4)) ||
                     (hint == 24 && p[9] == 0))) {
            off = hint;
            /* A verified 20-byte IPv4 header contributes zero modulo 65535. */
            skip = 20;
            used_hint++;
        } else switch (p[9]) {
        case 0: off = 24; break;
        case 2: off = 12; break;
        case 3: case 4: off = 18; break;
        default: goto cancel;
        }
        if (n < off+40 || p[off-2] != 8 || p[off-1]) goto cancel;
        const uint8_t *ip = p+off;
        unsigned len = ip[2]*256u+ip[3];
        if (ip[0] != 0x45 || (ip[6]&63) || ip[7] || ip[9] != 6 ||
            len < 40 || len > 1500 || off+len != 9+p[5]+256u*p[6]) goto cancel;
        memcpy(candidate.prefix, ip, 40);
        candidate.handle = handle;
        candidate.size = candidate.left = len-20;
        candidate.used = candidate.total = 0;
        candidate.pos = 4;
        off += 20;
    } else {
        if ((p[2]&0x30) != 0x10 || !candidate.left || handle != candidate.handle)
            goto cancel;
        hci_connection_t *conn = hci_connection_for_handle(handle);
        if (!conn || conn->acl_recombination_pos != candidate.pos) goto cancel;
    }
    if (n-off > candidate.left) goto cancel;
    unsigned part = fold(sum) + 65535 - fold(sum16(p,off-skip));
    candidate.total = fold(candidate.total + align_sum(part, off ^ candidate.used));
    candidate.pos += n-5;
    candidate.used += n-off;
    candidate.left -= n-off;
    candidate.active = !candidate.left;
    return;
cancel:
    candidate.left = 0;
}

/* NO_SYS input is synchronous. Never carry a pbuf reference across calls. */
static err_t bind_input(struct pbuf *p, struct netif *nic)
{
    if (candidate.active) {
        unsigned t = DOWN;
        candidate.active = 0;
        const uint8_t *eth = p->payload;
        if (!p->next && p->len == candidate.size+34 && p->tot_len == p->len &&
            eth[12] == 8 && !eth[13] && !memcmp(eth+14, candidate.prefix, 40)) {
            candidate.bound = p;
            candidate.tcp = eth+34;
        }
        meter.prep_ticks += t - DOWN;
    }
    err_t result = ethernet_input(p,nic);
    candidate.bound = NULL;
    return result;
}

/* Only tcp_in.o maps its receive checksum call here. The caller still
 * rejects nonzero results via lwIP's regular checksum error path. */
__attribute__((noinline,used,retain))
u16_t pan_tcp_sum(struct pbuf *p, u8_t proto, u16_t n,
                  const ip_addr_t *src, const ip_addr_t *dst)
{
    unsigned t = DOWN;
    meter.calls++;
    meter.seen += n;
    int match = enabled() && p == candidate.bound && p->payload == candidate.tcp &&
        !p->next && p->len == n && p->tot_len == n && n == candidate.size && proto == 6;
    candidate.bound = NULL;
    u16_t result;
    if (match) {
        unsigned sum = candidate.total + sum16((const uint8_t *)src,4)
                     + sum16((const uint8_t *)dst,4) + 6*256u + ((n & 255)<<8) + (n>>8);
        result = (u16_t)~fold(sum);
        if (meter.mode == 1) {
            u16_t ref = ip_chksum_pseudo(p,proto,n,src,dst);
            meter.check++;
            meter.mismatch += ref != result;
            result = ref;
        } else {
            meter.fast++;
            meter.octets += n;
        }
    } else {
        meter.local++;
        result = ip_chksum_pseudo(p,proto,n,src,dst);
    }
    meter.bad += result != 0;
    meter.sum_ticks += t - DOWN;
    return result;
}
