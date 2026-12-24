/* One outstanding request across all services; no pbuf retained across polls. */
struct rpc_slot {
    volatile unsigned request, magic, addr, local, epoch, now, pad[2];
    volatile unsigned op, size, data[14];
    volatile unsigned reply, result, tail[22];
};
_Static_assert(sizeof(struct rpc_slot) == 192, "RPC layout");
static struct rpc_slot *const slot_icmp = (void *)0x30100520u;
static unsigned submitted, completed, errors_icmp, expired, peak_ms, total_ms, cancelled;
enum { UDP_PENDING = 4, STACK_PENDING = 5, CONTROL_PENDING = 6, RETIRING = 7 };
static unsigned sent_at, pending_mode, delayed_replies;

static int guards_ok(void)
{
    return BT_MMIO(0x3010051cu) == 0x89abcdefu &&
           BT_MMIO(0x301005e0u) == 0x76543210u && slot_icmp->magic == 0x31435052u;
}

__attribute__((noinline))
int echo_start(unsigned now, unsigned seq, unsigned tag_value)
{
    if (!enabled() || pending_mode || expired || errors_icmp || submitted == ~0u)
        return 0;
    if (!guards_ok()) {
        errors_icmp++;
        return 0;
    }
    pending_mode = meter.mode;
    sent_at = now;
    slot_icmp->op = 0x13;
    slot_icmp->size = 8;
    slot_icmp->data[0] = seq;
    slot_icmp->data[1] = tag_value;
    slot_icmp->request = ++submitted;
    return 1;
}

void echo_cancel(void)
{
    if (pending_mode && pending_mode!=RETIRING) {
        cancelled++;
        pending_mode = 0;
        /* Never reuse the slot after abandoning an outstanding request. */
        expired++;
    }
}

__attribute__((noinline))
int echo_poll(unsigned now, unsigned *header)
{
    unsigned age = now - sent_at, mode = pending_mode;
    if (!mode) return -1;
    /* Disk I/O can delay this poll by hundreds of ms. The slot belongs
     * to this request until a matching publication or a hard fence. */
    if (!guards_ok()) {
        errors_icmp++;
    } else if (slot_icmp->reply != submitted) {
        if (age < (mode == STACK_PENDING ? 500u : 100u)) return 0;
        expired++;
    } else {
        unsigned result = slot_icmp->result;
        if (mode == STACK_PENDING ? (result < 2048 && (result&255)<=144 &&
            result!=1 && (!(result&1024) || (result&255)==144)) :
            mode == UDP_PENDING ? (result == 0 || result == 2) :
            (!slot_icmp->tail[0] && (result & 65535) == 8)) {
            *header = result;
            if (age >= 100) delayed_replies++;
            completed++;
            total_ms += age;
            if (age > peak_ms) peak_ms = age;
            pending_mode = 0;
            return mode;
        }
        errors_icmp++;
    }
    pending_mode = 0;
    return -1;
}

#include "lwip/raw.h"

enum { LANE_BASE = 42424, LANE_PORTS = 2, LANE_DEPTH = 4 };
static struct raw_pcb *lane_pcb;
struct incoming {
    ip_addr_t peer, local;
    unsigned wire[36], n, compare;
};
static struct incoming inbox[LANE_DEPTH];
static unsigned head_udp, depth_udp, high_udp, lane_epoch;
static unsigned accepted_udp, rejected_udp, replay_udp, dropped_udp;

__attribute__((noinline))
static int lane_submit(unsigned now, const struct incoming *q)
{
    if (!enabled() || pending_mode || expired || errors_icmp || submitted == ~0u)
        return 0;
    if (!guards_ok()) {
        errors_icmp++;
        return 0;
    }
    pending_mode = UDP_PENDING;
    sent_at = now;
    slot_icmp->op = 0x24;
    slot_icmp->size = q->n;
    slot_icmp->addr = ip4_addr_get_u32(&q->peer);
    slot_icmp->local = ip4_addr_get_u32(&q->local);
    slot_icmp->epoch = lane_epoch;
    slot_icmp->now = now;
    for (unsigned i = 0; i < (q->n+3)/4; ++i) {
        if (i < 14) slot_icmp->data[i] = q->wire[i];
        else slot_icmp->tail[i-14] = q->wire[i];
    }
    slot_icmp->request = ++submitted;
    return 1;
}

/* Only intercept the two lab ports for the leased IPv4 address. */
static u8_t lane_rx(void *ctx, struct raw_pcb *pcb, struct pbuf *p, const ip_addr_t *addr)
{
    (void)ctx;
    (void)pcb;
    unsigned offset = ip_current_header_tot_len();
    uint8_t ports[4];
    if (!netif_default || !ip_addr_cmp(addr, netif_ip4_gw(netif_default)) ||
        !ip_addr_cmp(ip_current_dest_addr(), netif_ip4_addr(netif_default)) ||
        pbuf_copy_partial(p, ports, 4, offset) != 4) return 0;
    unsigned local = 256u*ports[2] + ports[3];
    if (local < LANE_BASE || local >= LANE_BASE+LANE_PORTS) return 0;
    struct incoming *q = &inbox[(head_udp + depth_udp) % LANE_DEPTH];
    if (depth_udp < LANE_DEPTH && offset == 20 &&
        p->tot_len >= 44 && p->tot_len <= sizeof q->wire &&
        pbuf_copy_partial(p, q->wire, p->tot_len, 0) == p->tot_len) {
        q->n = p->tot_len;
        if (q->n & 3) q->wire[q->n/4] &= (1u << (8*(q->n&3))) - 1;
        q->peer = *addr;
        q->local = *ip_current_dest_addr();
        q->compare = meter.mode == 1;
        if (++depth_udp > high_udp) high_udp = depth_udp;
    } else dropped_udp++;
    pbuf_free(p);
    return 1;
}

static void lane_close(void)
{
    raw_remove(lane_pcb);
    lane_pcb = NULL;
    lane_epoch++;
    dropped_udp += depth_udp;
    depth_udp = 0;
    if (pending_mode == UDP_PENDING) pending_mode=RETIRING;
}

static unsigned wire_diff, wire_bad, wire_ticks, wire_calls, wire_checked;

/* ARM9 reference in compare mode. Network-order bytes in host memory. */
static unsigned reference_sum(unsigned n, const unsigned *ip)
{
    unsigned s = sum16((const uint8_t *)ip+12, 8) + (17+n-20)*256u;
    return 65535u - fold(s + sum16((const uint8_t *)ip+20, n-20));
}

static unsigned lane_word(unsigned i)
{
    return i < 14 ? slot_icmp->data[i] : slot_icmp->tail[i-14];
}

__attribute__((noinline))
static int lane_build(const struct incoming *q, unsigned status, unsigned *response)
{
    if (status == 2) {
        wire_bad++;
        return 0;
    }
    unsigned n = q->n;
    if (n < 44 || n > 144) return -1;
    if (q->wire[8] >> 31) n = 44;
    unsigned ports = (q->wire[5] << 16) | (q->wire[5] >> 16);
    if (q->compare) {
        if (fold(sum16((const uint8_t *)q->wire,20)) != 65535 ||
            reference_sum(q->n, q->wire)) return -1;
        response[0] = (n << 24) | 0x45;
        response[1] = 0x00400000;
        response[2] = 0x1140;
        response[3] = q->wire[4];
        response[4] = q->wire[3];
        response[2] |= (65535u - fold(sum16((const uint8_t *)response,20))) << 16;
        response[5] = ports;
        response[6] = (n-20) << 8;
        response[7] = lane_word(7);
        response[8] = q->wire[8];
        response[9] = q->wire[9];
        response[10] = lane_word(10);
        for (unsigned i = 11; i < (n+3)/4; ++i) response[i] = q->wire[i];
        unsigned check = reference_sum(n, response);
        response[6] |= (check ? check : 65535u) << 16;
        for (unsigned i = 0; i < (n+3)/4; ++i)
            if (response[i] != lane_word(i)) return -1;
        wire_checked++;
    } else {
        for (unsigned i = 0; i < (n+3)/4; ++i) response[i] = lane_word(i);
    }
    if (response[0] != ((n<<24)|0x45) || response[1] != 0x00400000 ||
        (response[2]&65535) != 0x1140 || response[3] != ip4_addr_get_u32(&q->local) ||
        response[4] != ip4_addr_get_u32(&q->peer) || response[5] != ports ||
        (response[6]&65535) != ((n-20)<<8) || !(response[6]>>16) || response[7] > 2 ||
        response[8] != q->wire[8] || response[9] != q->wire[9]) return -1;
    return 1;
}

static void lane_reply(const struct incoming *q, unsigned status)
{
    unsigned response[36];
    unsigned before = DOWN;
    int ok = lane_build(q, status, response);
    wire_ticks += before - DOWN;
    wire_calls++;
    if (ok < 0) { wire_diff++; errors_icmp++; return; }
    if (!ok) return;
    if (response[7] == 1) accepted_udp++;
    else if (response[7] == 2) replay_udp++;
    else rejected_udp++;
    unsigned n = response[0] >> 24;
    struct pbuf *p = pbuf_alloc(PBUF_LINK, n, PBUF_RAM);
    if (!p || pbuf_take(p, response, n) != ERR_OK ||
        raw_sendto_if_src(lane_pcb, p, &q->peer, netif_default, &q->local) != ERR_OK)
        dropped_udp++;
    if (p) pbuf_free(p);
}

static void lane_tick(int up)
{
    if (!up || !enabled() || expired || errors_icmp) {
        if (lane_pcb) lane_close();
        return;
    }
    if (!lane_pcb) {
        lane_pcb = raw_new(IP_PROTO_UDP);
        if (!lane_pcb) return;
        raw_set_flags(lane_pcb, RAW_FLAGS_HDRINCL);
        raw_recv(lane_pcb, lane_rx, NULL);
    }
    if (pending_mode == UDP_PENDING) {
        unsigned result;
        int state = echo_poll(sys_now(), &result);
        if (!state) return;
        if (state == UDP_PENDING) lane_reply(&inbox[head_udp], result);
        else dropped_udp++;
        head_udp = (head_udp+1) % LANE_DEPTH;
        depth_udp--;
    }
    if (!pending_mode && depth_udp) {
        struct incoming *q = &inbox[head_udp];
        lane_submit(sys_now(), q);
    }
}

#include "lwip/dns.h"
struct fragment { unsigned n; unsigned char b[592]; };
static struct fragment inputs[8], outframe;
static unsigned front, depth, consumed, next_call, active_call;
static unsigned stack_epoch, stack_fenced, stack_data, stack_drop;
static unsigned stack_more, stack_timer, started, bound, launched;
static unsigned frame_tx, frame_rx, resolves;
static int cm4_queue(const unsigned char *, unsigned);

struct call {
    unsigned owner, queued, done, discard, w[36];
};
static struct call calls[3];
static dns_found_callback dns_done;
static void *dns_arg;
static char dns_name[96];

static void request(struct call *c,unsigned op)
{
    c->w[0]=op;
    c->w[1]=c-calls;
    c->queued=1;
    c->done=0;
}

int pan_socket(unsigned pid,unsigned *w)
{
    if (!bound || stack_fenced || !pid) return -ENODEV_;
    struct call *c=NULL;
    for (unsigned i=0;i<2;i++) if (calls[i].owner==pid) c=&calls[i];
    unsigned op=w[0];
    if (!op) {
        if (!c) return -EBADF_;
        if (!c->done) return -EAGAIN_;
        memcpy(w,c->w,sizeof c->w);
        c->done=0;
        if (!w[0]) memset(c,0,sizeof *c);
        return 0;
    }
    if (op>9 || (op==4 && (!w[2] || w[2]>128))) return -EINVAL_;
    /* op 8 SETOPT and op 9 GETOPT: w[2] option 0 TCP delay,
     * w[3] boolean value for SETOPT. Existing owner required below. */
    if ((op==8 || op==9) && (w[2]!=0 || (op==8 && w[3]>1))) return -EINVAL_;
    if (!c) {
        if (op>3) return -EBADF_;
        for (unsigned i=0;i<2;i++) if (!calls[i].owner) { c=&calls[i]; break; }
        if (!c) return -EMFILE_;
        c->owner=pid;
    } else if (c->queued || c->done || c->discard || active_call==1+(unsigned)(c-calls))
        return -EBUSY_;
    memcpy(c->w,w,sizeof c->w);
    if ((op==2 || op==3) && !w[2]) c->w[2]=netif_ip4_gw(netif_default)->addr;
    request(c,op);
    return 0;
}

void pan_socket_drop(unsigned pid)
{
    for (unsigned i=0;i<2;i++) if (calls[i].owner==pid && pid) {
        calls[i].discard=1;
        if (active_call!=i+1) request(&calls[i],6);
    }
}

err_t cm4_resolve(const char *name,ip_addr_t *ip,dns_found_callback cb,void *arg)
{
    if (!bound || stack_fenced || strlen(name)>=sizeof dns_name)
        return dns_gethostbyname(name,ip,cb,arg);
    if (ipaddr_aton(name,ip)) return ERR_OK;
    if (dns_done || calls[2].queued || active_call==3) return ERR_MEM;
    dns_done=cb;
    dns_arg=arg;
    memcpy(dns_name,name,strlen(name)+1);
    memcpy(calls[2].w+4,dns_name,strlen(name)+1);
    request(&calls[2],1);
    return ERR_INPROGRESS;
}

static void completed_call(void)
{
    struct call *c=&calls[active_call-1];
    active_call=0;
    for (unsigned i=0;i<36;i++) c->w[i]=lane_word(i);
    if (c==calls+2) {
        if (!dns_done) return;
        if (c->w[0]==1) { request(c,7); return; }
        ip_addr_t a={c->w[2]};
        dns_found_callback cb=dns_done;
        dns_done=NULL;
        int ok=c->w[0]==2 && a.addr;
        request(c,6);
        if (ok) resolves++;
        cb(dns_name,ok?&a:NULL,dns_arg);
    } else if (c->discard) {
        if (!c->w[0]) memset(c,0,sizeof *c);
        else request(c,6);
    } else c->done=1;
}

/* Inspect only enough to select a consumer. Control and extensions stay
 * with the single BTstack owner; ARP also reaches the ARM9 neighbor cache. */
int cm4_input(const uint8_t *p,unsigned n)
{
    if (!started || stack_fenced || !n) return 0;
    unsigned t=p[0], h=!t?15:t==2?3:9;
    if (t==1 || t>4 || n<h || p[h-2]!=8) return 0;
    int arp=p[h-1]==6;
    if (arp) {
        if (n<h+28 || (bound && p[h+7]!=2)) return 0;
    } else {
        if (p[h-1] || n<h+28 || p[h]!=0x45 || (p[h+6]&0x3f) || p[h+7]) return 0;
        unsigned proto=p[h+9], src=p[h+20]*256+p[h+21], dst=p[h+22]*256+p[h+23];
        int gateway=bound && !memcmp(p+h+12,netif_ip4_gw(netif_default),4);
        int selected=(proto==17 && ((src==67 && dst==68) ||
                      (src==53 && dst>=44000 && dst<48000) || (gateway && dst==42427))) ||
                     (proto==6 && gateway && dst==42426) ||
                     ((proto==6 || proto==17) && dst>=43000 && dst<(proto==6?43066u:43002u)) ||
                     (proto==1 && gateway && p[h+20]==8 && p[h+24]==0x4d && p[h+25]==0x34);
        if (!selected) return 0;
    }
    if (n>591 || depth==8) stack_drop++;
    else {
        struct fragment *q=&inputs[(front+depth++)%8];
        memcpy(q->b,p,n);
        q->n=n;
        frame_rx++;
    }
    return !arp;
}

/* Keep ARM TCP PCBs alive on the same BNEP channel while the ARM DHCP
 * client verifies a recent, still-valid CM4 lease. A NAK clears the
 * address in lwIP, and a changed ACK follows normal netif semantics. */
enum { HANDOFF_MS = 15000 };
static unsigned handoff, lease_safe, lease_sample;

static void arm_dhcp(struct netif *nic)
{
    handoff = bound && lease_safe && sys_now() - lease_sample < HANDOFF_MS;
    bound = lease_safe = 0;
    if (!handoff)
        netif_set_addr(nic, IP4_ADDR_ANY4, IP4_ADDR_ANY4, IP4_ADDR_ANY4);
    status(dhcp_start(nic) == ERR_OK ? "ARM DHCP" : "DHCP failed");
}

int pan_lease_up(struct netif *nic)
{
    if (bound || dhcp_supplied_address(nic)) {
        handoff = 0;
        return 1;
    }
    if (!handoff) return 0;
    if (!ip4_addr_isany_val(*netif_ip4_addr(nic)) && sys_now() - lease_sample < HANDOFF_MS)
        return 1;
    handoff = 0;
    netif_set_addr(nic, IP4_ADDR_ANY4, IP4_ADDR_ANY4, IP4_ADDR_ANY4);
    return 0;
}

static void stack_stop(void)
{
    if (pending_mode==STACK_PENDING) echo_cancel();
    stack_fenced=1;
    if (dns_done) { dns_found_callback cb=dns_done; dns_done=NULL; cb(dns_name,NULL,dns_arg); }
}

static void stack_finish(struct netif *nic,unsigned result)
{
    if (slot_icmp->pad[1] && slot_icmp->local) {
        ip_addr_t a={slot_icmp->local}, mask={slot_icmp->now}, gw={slot_icmp->addr};
        ip_addr_t dns={slot_icmp->pad[0]};
        if (!bound || !ip_addr_cmp(&a,netif_ip4_addr(nic)) ||
            !ip_addr_cmp(&mask,netif_ip4_netmask(nic)) || !ip_addr_cmp(&gw,netif_ip4_gw(nic)))
            netif_set_addr(nic,&a,&mask,&gw);
        if (dns.addr) dns_setserver(0,&dns);
        lease_safe=slot_icmp->size==1;
        lease_sample=sent_at;
        bound=1;
    } else if (bound) {
        bound=lease_safe=0;
        netif_set_addr(nic,IP4_ADDR_ANY4,IP4_ADDR_ANY4,IP4_ADDR_ANY4);
    }
    stack_more=result&256;
    if (active_call) {
        if (!(result&1024)) { stack_stop(); return; }
        completed_call();
        return;
    }
    unsigned n=result&255;
    if (!n) return;
    if (outframe.n+n>591 || (outframe.n&3)) { stack_stop(); return; }
    for (unsigned i=0;i<(n+3)/4;i++) {
        unsigned word=lane_word(i);
        memcpy(outframe.b+outframe.n+4*i,&word,4);
    }
    outframe.n+=n;
    if (result&512) {
        if (!cm4_queue(outframe.b,outframe.n)) stack_drop++;
        else frame_tx++;
        outframe.n=0;
    }
}

static void stack_tick(struct netif *nic)
{
    unsigned now=sys_now();
    if (pending_mode==STACK_PENDING) {
        unsigned result;
        int rc=echo_poll(now,&result);
        if (!rc) return;
        if (rc!=STACK_PENDING) { stack_stop(); return; }
        stack_finish(nic,result);
    }
    if (bound) launched=now;
    if (expired || errors_icmp || (!bound && now-launched>=15000)) stack_stop();
    if (stack_fenced || pending_mode) return;
    unsigned words[36]={0}, n=0, kind=0, off=0;
    if (!started) {
        stack_epoch=pan_random();
        memcpy(words,nic->hwaddr,6);
        memcpy((uint8_t *)words+6,nap,6);
        n=12; kind=1; started=1;
    } else if (!stack_more && depth) {
        struct fragment *q=&inputs[front];
        off=consumed;
        n=q->n-consumed;
        if (n>144) n=144;
        memcpy(words,q->b+consumed,n);
        consumed+=n;
        kind=2;
        if (consumed==q->n) { kind=3; consumed=0; front=(front+1)%8; depth--; stack_data++; }
    } else if (!stack_more) {
        for (unsigned i=0;i<3;i++) {
            unsigned j=next_call;
            next_call=(j+1)%3;
            if (!calls[j].queued) continue;
            calls[j].queued=0;
            active_call=j+1;
            memcpy(words,calls[j].w,sizeof words);
            kind=4; n=144;
            break;
        }
        if (!kind && now-stack_timer<100) return;
    }
    if (!guards_ok() || submitted==~0u) { stack_stop(); return; }
    for (unsigned i=0;i<(n+3)/4;i++) {
        if (i<14) slot_icmp->data[i]=words[i];
        else slot_icmp->tail[i-14]=words[i];
    }
    stack_timer=sent_at=now;
    pending_mode=STACK_PENDING;
    slot_icmp->op=0x25;
    slot_icmp->size=n;
    slot_icmp->epoch=stack_epoch;
    slot_icmp->now=now;
    slot_icmp->addr=off;
    slot_icmp->pad[0]=pan_random();
    slot_icmp->pad[1]=kind;
    slot_icmp->request=++submitted;
}

#include "control.inc"
