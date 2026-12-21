/* Freestanding CM4 UDP application interface. One descriptor per local
 * port, one incoming message per dispatch, no shared pointers. */
typedef unsigned u32;
enum { FIRST = 42424, PORTS = 2, CLIENTS = 2 };
struct peer { u32 addr, port; };
struct message { u32 verb, nonce, seq, value; };
struct session {
    struct peer peer;
    struct message last;
    u32 time, sum, length, tail[25];
};
struct endpoint {
    u32 fd, port;
    struct session clients[CLIENTS];
};
struct table {
    u32 epoch, serial, ready;
    struct endpoint sockets[PORTS];
};
#define table_ptr ((struct table *)0x10048000u)
#include "lane.h"
_Static_assert(sizeof(struct lane) == 192, "mailbox");
_Static_assert(sizeof(struct table) <= 768, "private table");

static struct endpoint *lookup(u32 fd)
{
    struct endpoint *s = &table_ptr->sockets[fd & 1];
    return fd && s->fd == fd ? s : 0;
}

static u32 udp_socket(void)
{
    for (u32 i = 0; i < PORTS; ++i) {
        struct endpoint *s = &table_ptr->sockets[i];
        if (!s->fd && table_ptr->serial < 0x7fffffff) {
            s->fd = (++table_ptr->serial << 1) | i;
            return s->fd;
        }
    }
    return 0;
}

static int udp_bind(u32 fd, u32 port)
{
    struct endpoint *s = lookup(fd);
    if (!s || s->port || port < FIRST || port >= FIRST + PORTS) return 0;
    for (u32 i = 0; i < PORTS; ++i)
        if (table_ptr->sockets[i].port == port) return 0;
    s->port = port;
    return 1;
}

static void udp_close(u32 fd)
{
    struct endpoint *s = lookup(fd);
    if (!s) return;
    for (u32 i = 0; i < CLIENTS; ++i) s->clients[i].last.nonce = 0;
    s->fd = s->port = 0;
}

/* Little-endian wire words. Scratch padding is zeroed on every request. */
static u32 checksum(u32 sum, const u32 *packet, u32 n)
{
    for (unsigned i = 0; i < n; ++i)
        sum += (packet[i] & 65535) + (packet[i] >> 16);
    sum = (sum & 65535) + (sum >> 16);
    return ~(sum + (sum >> 16)) & 65535;
}

static u32 udp_check(const u32 *ip, u32 n)
{
    u32 sum = (17 + n - 20) << 8;
    for (unsigned i = 3; i < 5; ++i)
        sum += (ip[i] & 65535) + (ip[i] >> 16);
    return checksum(sum, ip+5, (n-20+3)/4);
}

static int udp_recvfrom(u32 fd, const u32 *ip, struct peer *p, struct message *msg)
{
    struct endpoint *s = lookup(fd);
    if (!s || !s->port || s->port != __builtin_bswap16(ip[5] >> 16)) return 0;
    p->addr = ip[3];
    p->port = __builtin_bswap16(ip[5]);
    msg->verb = ip[7];
    msg->nonce = ip[8];
    msg->seq = ip[9];
    msg->value = ip[10];
    return p->addr && p->port;
}

static int udp_sendto(u32 fd, volatile struct lane *m, const struct peer *p,
                      u32 *ip, u32 n, u32 decision, u32 sum)
{
    struct endpoint *s = lookup(fd);
    if (!s || !s->port || !p->addr || !p->port) return 1;
    ip[0] = 0x45 | (n << 24);
    ip[1] = 0x00400000; /* Atomic datagram, DF and ID zero */
    ip[2] = 0x1140;
    ip[3] = m->local;
    ip[4] = p->addr;
    ip[2] |= checksum(0, ip, 5) << 16;
    ip[5] = __builtin_bswap16(s->port) | ((u32)__builtin_bswap16(p->port) << 16);
    ip[6] = (n-20) << 8;
    ip[7] = decision;
    ip[10] = sum;
    u32 check = udp_check(ip,n);
    ip[6] |= (check ? check : 65535u) << 16;
    for (unsigned i = 0; i < (n+3)/4; ++i) {
        if (i < 14) m->data[i] = ip[i];
        else m->tail[i-14] = ip[i];
    }
    return 0;
}

static u32 apply(struct endpoint *s, struct peer p, struct message msg,
                 u32 now, u32 *sum, const u32 *tail, u32 length)
{
    struct session *free_slot = 0, *closed = 0, *match = 0;
    if (!msg.nonce) return 0;
    for (u32 i = 0; i < CLIENTS; ++i) {
        struct session *c = &s->clients[i];
        if (!c->last.nonce || now - c->time >= 10000) {
            free_slot = c;
        } else if (c->last.nonce == msg.nonce && c->peer.addr == p.addr &&
                   c->peer.port == p.port) {
            match = c;
        } else if (c->last.verb == 3) {
            closed = c;
        }
    }
    if (!match) {
        match = free_slot ? free_slot : closed;
        if (!match || msg.verb != 1 || msg.seq) return 0;
        match->peer = p;
        match->sum = 0;
    } else if (match->last.seq == msg.seq) {
        if (match->last.verb != msg.verb || match->last.value != msg.value) return 0;
        if (match->length != length) return 0;
        for (u32 i = 0; i < (length+3)/4; ++i)
            if (tail[i] != match->tail[i]) return 0;
        *sum = match->sum;
        return 2;
    } else {
        if (match->last.verb == 3 || !msg.seq || msg.seq != match->last.seq+1)
            return 0;
        if (msg.verb == 2) match->sum += msg.value;
        else if (msg.verb != 3) return 0;
    }
    match->length = length;
    for (u32 i = 0; i < (length+3)/4; ++i) match->tail[i] = tail[i];
    match->last = msg;
    match->time = now;
    *sum = match->sum;
    return 1;
}

int dispatch(volatile struct lane *m)
{
    u32 *ip = (u32 *)0x10048400u;
    u32 n = m->size;
    if (n < 44 || n > 144) return 2;
    for (unsigned i = 0; i < (n+3)/4; ++i)
        ip[i] = i < 14 ? m->data[i] : m->tail[i-14];
    if (n & 3) ip[n/4] &= (1u << (8*(n&3))) - 1;
    if ((ip[0] & 0xffff00ffu) != (0x45u | (n<<24)) ||
        (ip[1] & 0xffbf0000u) || !(ip[2]&255) || (ip[2]&0xff00) != 0x1100 ||
        !ip[3] || !ip[4] || ip[3] != m->addr || ip[4] != m->local ||
        checksum(0,ip,5)) return 2;
    u32 index = (u32)__builtin_bswap16(ip[5] >> 16) - FIRST;
    if (index >= PORTS || !(ip[5] & 65535) ||
        (ip[6] & 65535) != ((n-20) << 8) || !(ip[6] >> 16) ||
        udp_check(ip,n)) return 2;
    struct table *t = table_ptr;
    if (!t->ready || t->epoch != m->epoch) {
        t->ready = 0;
        for (u32 i = 0; i < PORTS; ++i) udp_close(t->sockets[i].fd);
        for (u32 i = 0; i < PORTS; ++i)
            if (!udp_bind(udp_socket(), FIRST+i)) return 1;
        t->epoch = m->epoch;
        t->ready = 1;
    }
    struct endpoint *s = &t->sockets[index];
    struct peer p;
    struct message msg;
    if (!udp_recvfrom(s->fd, ip, &p, &msg)) return 1;
    u32 sum = 0;
    u32 decision = apply(s, p, msg, m->now, &sum, ip+11, n-44);
    /* Nonce bit 31 requests a compact acknowledgement. */
    if (msg.nonce >> 31) n = 44;
    return udp_sendto(s->fd, m, &p, ip, n, decision, sum);
}
