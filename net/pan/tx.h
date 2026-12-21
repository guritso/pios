/* Link output in the cooperative loop. Own queued bytes, never lwIP pbuf refs. */
#pragma once
#include "lwip/stats.h"
#include "lwip/netif.h"
#include <string.h>
#include <stdio.h>

struct tx_frame {
    uint16_t size, encoded;
    uint8_t data[1514];
};
struct tx_fifo {
    struct tx_frame *slots;
    unsigned limit, head, count;
};
static struct tx_frame interactive[8], ordinary[16];
static struct tx_fifo fast = {interactive, 8, 0, 0}, bulk = {ordinary, 16, 0, 0};
static unsigned merged;
static unsigned burst, full, errors, sent_frames, sent_ssh, peak;
static uint16_t network_cid;

enum tx_health { TX_OK, TX_WARN, TX_STALLED };
static unsigned blocked_since;
static int tracking_tx, warned_tx, reported_tx;

/* Check only after tx_poll on the scheduler stack. A nonempty queue
 * alone is normal. Only continuous backpressure with no dequeue counts.
 * Report prolonged stalls without changing link state. */
static enum tx_health tx_health_check(unsigned now)
{
    if (!network_cid || (!fast.count && !bulk.count)) {
        tracking_tx = 0;
        return TX_OK;
    }
    if (!tracking_tx) {
        tracking_tx = 1;
        warned_tx = reported_tx = 0;
        blocked_since = now;
    }
    if (reported_tx) return TX_OK;
    if (now - blocked_since >= 30000u) { reported_tx = 1; return TX_STALLED; }
    if (!warned_tx && now - blocked_since >= 2000u) {
        warned_tx = 1;
        return TX_WARN;
    }
    return TX_OK;
}

static int priority_frame(const uint8_t *p, unsigned n)
{
    if (n < 14)
        return 0;
    if (p[12] == 8 && p[13] == 6)
        return 1; /* ARP */
    if (n < 34 || p[12] != 8 || p[13] != 0 || (p[14] >> 4) != 4 || p[23] != 6 || (p[20] & 31) ||
        p[21])
        return 0;
    unsigned off = 14 + 4 * (p[14] & 15);
    return off >= 34 && off + 20 <= n && (((unsigned)p[off] << 8) | p[off + 1]) == ssh_listener_port();
}

/* Keep the first pending cumulative ACK, then replace only a strictly
 * superseded tail. Preserve duplicate ACKs, loss signalling, window
 * changes, TCP options and packets from any other flow. */
static int ack_advances(const uint8_t *a, const uint8_t *b)
{
    if (a[12] != 8 || a[13] || a[14] != 0x45 || a[16] || a[17] != 40 ||
        (a[20] & 0x3f) || a[21] || a[23] != 6 || a[46] != 0x50 || a[47] != 0x10 ||
        !(a[48] | a[49]) || a[52] || a[53]) return 0;
    /* Exclude IP ID, both checksums and the cumulative ACK number. */
    if (memcmp(a, b, 18) || memcmp(a + 20, b + 20, 4) ||
        memcmp(a + 26, b + 26, 16) || memcmp(a + 46, b + 46, 4) ||
        b[52] || b[53]) return 0;
    uint32_t old = 0, next = 0;
    for (unsigned i = 42; i < 46; i++) {
        old = (old << 8) | a[i];
        next = (next << 8) | b[i];
    }
    return next != old && next - old <= 65535u;
}

static err_t pan_output(struct netif *nic, struct pbuf *p)
{
    (void)nic;
    if (!network_cid)
        return ERR_IF;
    if (p->tot_len < 14 || p->tot_len > sizeof ordinary[0].data)
        return ERR_VAL;
    uint8_t header[96];
    unsigned n = pbuf_copy_partial(p, header, sizeof header, 0);
    struct tx_fifo *q = priority_frame(header, n) ? &fast : &bulk;
    if (q == &bulk && n == 54 && p->tot_len == 54 && q->count >= 2) {
        unsigned i = (q->head + q->count - 1) % q->limit;
        struct tx_frame *tail = &q->slots[i];
        struct tx_frame *prev = &q->slots[(i + q->limit - 1) % q->limit];
        if (!tail->encoded && !prev->encoded && tail->size == 54 && prev->size == 54 &&
            ack_advances(prev->data, tail->data) && ack_advances(tail->data, header)) {
            memcpy(tail->data, header, 54);
            merged++;
            return ERR_OK;
        }
    }
    if (q->count == q->limit) {
        full++;
        return ERR_MEM;
    }
    struct tx_frame *f = &q->slots[(q->head + q->count) % q->limit];
    f->encoded = 0;
    f->size = pbuf_copy_partial(p, f->data, p->tot_len, 0);
    if (f->size != p->tot_len)
        return ERR_BUF;
    q->count++;
    if (peak < fast.count + bulk.count)
        peak = fast.count + bulk.count;
    return ERR_OK;
}

static void tx_reset(uint16_t cid)
{
    network_cid = cid;
    tracking_tx = reported_tx = 0;
    burst = fast.head = fast.count = bulk.head = bulk.count = 0;
}
extern int cm4_send(uint16_t, uint8_t *, uint16_t);
static int cm4_queue(const unsigned char *p, unsigned n)
{
    if (!network_cid || bulk.count==bulk.limit || n>591) return 0;
    struct tx_frame *f=&bulk.slots[(bulk.head+bulk.count++)%bulk.limit];
    f->size=n;
    f->encoded=1;
    memcpy(f->data,p,n);
    return 1;
}

static void tx_poll(void)
{
    if (!network_cid || (!fast.count && !bulk.count) || !bnep_can_send_packet_now(network_cid))
        return;
    struct tx_fifo *q = fast.count && (!bulk.count || burst < 3) ? &fast : &bulk;
    struct tx_frame *f = &q->slots[q->head];
    int rc = f->encoded ? cm4_send(network_cid,f->data,f->size) : bnep_send(network_cid, f->data, f->size);
    if (rc == BTSTACK_ACL_BUFFERS_FULL)
        return;
    if (rc)
        errors++;
    else {
        sent_frames++;
        if (q == &fast && f->data[13] == 0)
            sent_ssh++;
    }
    burst = q == &fast ? burst + 1 : 0;
    q->head = (q->head + 1) % q->limit;
    q->count--;
    tracking_tx = 0;
}

static void tx_stats(char *out)
{
    const struct stats_mem *buf = lwip_stats.memp[MEMP_PBUF_POOL];
    const struct stats_mem *tcp = lwip_stats.memp[MEMP_TCP_PCB];
    snprintf(out, MSG,
             "TX %u SSH %u\nqueue %u+%u peak %u\nfull %u errors %u\n"
             "pbuf %u/%u err %u\nTCP %u/%u err %u\nmem err %u TCP drop %u",
             sent_frames, sent_ssh, fast.count, bulk.count, peak, full, errors, buf ? buf->used : 0,
             PBUF_POOL_SIZE, buf ? buf->err : 0, tcp ? tcp->used : 0, MEMP_NUM_TCP_PCB,
             tcp ? tcp->err : 0, lwip_stats.mem.err, lwip_stats.tcp.drop);
}
