#include "lwip/dhcp.h"
#include "lwip/dns.h"
#include "lwip/etharp.h"
#include "netif/ethernet.h"
#include "lwip/init.h"
#include "lwip/tcp.h"
#include "lwip/udp.h"
#include "lwip/timeouts.h"
#include "lane.h"

static struct netif nic;
static unsigned clock_ms, epoch, ready, head, queued, rng;
static unsigned char local[6], remote[6];
static struct { unsigned n; unsigned char data[592]; } frames[4];
static union { unsigned align; unsigned char b[608]; } assembly;
static unsigned used, offset;

uint32_t sys_now(void) { return clock_ms; }
uint32_t pan_random(void) { return rng = rng * 1664525u + 1013904223u; }

static err_t output(struct netif *iface, struct pbuf *p)
{
    (void)iface;
    if (p->tot_len < 14 || p->tot_len > 590 || queued == 4) return ERR_MEM;
    unsigned i = (head + queued) % 4;
    unsigned char h[14], *d = frames[i].data;
    if (pbuf_copy_partial(p,h,14,0)!=14) return ERR_BUF;
    int dst = memcmp(h,remote,6)!=0, src = memcmp(h+6,local,6)!=0;
    *d++ = dst ? (src ? 0 : 4) : (src ? 3 : 2);
    if (dst) { memcpy(d,h,6); d+=6; }
    if (src) { memcpy(d,h+6,6); d+=6; }
    if (pbuf_copy_partial(p,d,p->tot_len-12,12)!=p->tot_len-12) return ERR_BUF;
    frames[i].n = d-frames[i].data+p->tot_len-12;
    queued++;
    return ERR_OK;
}

static int input(unsigned char *b, unsigned n)
{
    unsigned type = b[0], h = !type ? 15 : type==2 ? 3 : 9;
    if (type==1 || type>4 || n<h || n-h>576) return 0;
    struct pbuf *p = pbuf_alloc(PBUF_RAW,n-h+14,PBUF_RAM);
    if (!p) return 0;
    unsigned char *d = p->payload;
    memcpy(d,!type || type==4 ? b+1 : local,6);
    memcpy(d+6,!type ? b+7 : type==3 ? b+1 : remote,6);
    memcpy(d+12,b+h-2,n-h+2);
    if (ethernet_input(p,&nic)!=ERR_OK) pbuf_free(p);
    return 1;
}

static err_t setup(struct netif *iface)
{
    iface->name[0]='m'; iface->name[1]='4';
    iface->mtu=576;
    iface->flags=NETIF_FLAG_LINK_UP|NETIF_FLAG_BROADCAST|NETIF_FLAG_ETHARP;
    iface->hwaddr_len=6;
    memcpy(iface->hwaddr,local,6);
    iface->output=etharp_output;
    iface->linkoutput=output;
    return ERR_OK;
}
static err_t echo(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err)
{
    (void)arg;
    if (!p) {
        if (tcp_close(pcb) == ERR_OK) return ERR_OK;
        tcp_abort(pcb);
        return ERR_ABRT;
    }
    if (err || p->tot_len > 256) {
        pbuf_free(p);
        tcp_abort(pcb);
        return ERR_ABRT;
    }
    unsigned char bytes[256];
    pbuf_copy_partial(p, bytes, p->tot_len, 0);
    if (tcp_write(pcb, bytes, p->tot_len, TCP_WRITE_FLAG_COPY) != ERR_OK)
        return ERR_MEM;
    tcp_recved(pcb, p->tot_len);
    pbuf_free(p);
    tcp_output(pcb);
    return ERR_OK;
}

static err_t accept_echo(void *arg, struct tcp_pcb *pcb, err_t err)
{
    (void)arg;
    if (!pcb || err) return ERR_MEM;
    tcp_nagle_disable(pcb);
    tcp_recv(pcb, echo);
    return ERR_OK;
}

/* Single A record on a diagnostic port; no recursion or forwarding. */
static void answer(void *arg, struct udp_pcb *pcb, struct pbuf *p,
                   const ip_addr_t *peer, u16_t port)
{
    (void)arg;
    static const unsigned char question[] = {
        4,'v','i','t','a',4,'t','e','s','t',0,0,1,0,1
    };
    static const unsigned char rr[] = {192,12,0,1,0,1,0,0,0,5,0,4};
    unsigned char b[43];
    if (p->tot_len == 27 && pbuf_copy_partial(p,b,27,0) == 27 &&
        !(b[2]&0xfe) && !b[3] && !b[4] && b[5]==1 &&
        !(b[6]|b[7]|b[8]|b[9]|b[10]|b[11]) &&
        !memcmp(b+12,question,sizeof question)) {
        b[2] |= 0x84;
        b[7] = 1;
        memcpy(b+27,rr,sizeof rr);
        memcpy(b+39,netif_ip4_addr(&nic),4);
        struct pbuf *reply = pbuf_alloc(PBUF_TRANSPORT,sizeof b,PBUF_RAM);
        if (reply) {
            pbuf_take(reply,b,sizeof b);
            udp_sendto(pcb,reply,peer,port);
            pbuf_free(reply);
        }
    }
    pbuf_free(p);
}

#include "client.h"

static int start(volatile struct lane *m, unsigned char *b)
{
    epoch=m->epoch;
    memcpy(local,b,6);
    memcpy(remote,b+6,6);
    lwip_init();
    if (!netif_add(&nic,NULL,NULL,NULL,NULL,setup,ethernet_input)) return 0;
    netif_set_default(&nic);
    netif_set_up(&nic);
    struct tcp_pcb *tcp=tcp_new();
    if (!tcp || tcp_bind(tcp,IP_ADDR_ANY,42426)) return 0;
    tcp=tcp_listen(tcp);
    if (!tcp) return 0;
    tcp_accept(tcp,accept_echo);
    struct udp_pcb *udp=udp_new();
    if (!udp || udp_bind(udp,IP_ADDR_ANY,42427)) return 0;
    udp_recv(udp,answer,NULL);
    return dhcp_start(&nic)==ERR_OK;
}

/* Each request carries a bounded piece of one frame or one local call. */
unsigned stack_step(volatile struct lane *m)
{
    unsigned kind=m->pad[1], n=m->size;
    unsigned words[36]={0};
    if (n>144 || (ready && epoch!=m->epoch)) return 1;
    for (unsigned i=0;i<(n+3)/4;i++) words[i]=i<14 ? m->data[i] : m->tail[i-14];
    unsigned char *b=(void *)words;
    clock_ms=m->now;
    rng=m->pad[0];
    if (!ready && kind==1 && n==12) ready=start(m,b)?1:2;
    else if (ready!=1) return 1;
    else if (kind==2 || kind==3) {
        if (!n || used+n>591 || used!=m->addr) return 1;
        memcpy(assembly.b+used,b,n);
        used+=n;
        if (kind==3) {
            input(assembly.b,used);
            used=0;
        }
    } else if (kind==4 && n==144) {
        client(words);
    } else if (kind || n) return 1;
    if (ready!=1) return 1;
    sys_check_timeouts();
    m->local=netif_ip4_addr(&nic)->addr;
    m->addr=netif_ip4_gw(&nic)->addr;
    m->now=netif_ip4_netmask(&nic)->addr;
    m->pad[0]=dns_getserver(0)->addr;
    m->pad[1]=dhcp_supplied_address(&nic);
    /* Return handoff eligibility in the consumed request length. Reserve
     * two coarse ticks for timer phase and lease rounding. */
    const struct dhcp *d=netif_dhcp_data(&nic);
    m->size=m->pad[1] && d && (d->offered_t0_lease==0xffffffffu ||
                             d->t0_timeout > (unsigned)d->lease_used + 2);
    unsigned result=0;
    if (kind==4) result=1024|144;
    else if (queued) {
        unsigned left=frames[head].n-offset;
        n=left>144?144:left;
        memcpy(b,frames[head].data+offset,n);
        offset+=n;
        result=n;
        if (left==n) { head=(head+1)%4; queued--; offset=0; result|=512; }
    }
    for (unsigned i=0;i<((result&255)+3)/4;i++) {
        if (i<14) m->data[i]=words[i];
        else m->tail[i-14]=words[i];
    }
    return result|(queued?256:0);
}
