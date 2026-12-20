/* Link output in the cooperative loop. Own queued bytes, never lwIP pbuf refs. */
#pragma once
#include "lwip/stats.h"
#include "lwip/netif.h"
#include <string.h>
#include <stdio.h>

struct tx_frame {
    uint16_t size;
    uint8_t data[1514];
};
struct tx_fifo {
    struct tx_frame *slots;
    unsigned limit, head, count;
};
static struct tx_frame interactive[5], ordinary[16];
static struct tx_fifo fast = {interactive, 5, 0, 0}, bulk = {ordinary, 16, 0, 0};
static unsigned burst, full, errors, sent_frames, sent_ssh, peak;
static uint16_t network_cid;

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
    if (q->count == q->limit) {
        full++;
        return ERR_MEM;
    }
    struct tx_frame *f = &q->slots[(q->head + q->count) % q->limit];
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
    burst = fast.head = fast.count = bulk.head = bulk.count = 0;
}
static void tx_poll(void)
{
    if (!network_cid || (!fast.count && !bulk.count) || !bnep_can_send_packet_now(network_cid))
        return;
    struct tx_fifo *q = fast.count && (!bulk.count || burst < 3) ? &fast : &bulk;
    struct tx_frame *f = &q->slots[q->head];
    int rc = bnep_send(network_cid, f->data, f->size);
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
