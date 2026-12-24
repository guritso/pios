/* Two process endpoints plus a resolver slot for ARM9 network services. */
struct endpoint_client {
    struct tcp_pcb *tcp;
    struct udp_pcb *udp;
    unsigned state, count, generation, ip;
    unsigned char bytes[384];
};
static struct endpoint_client clients[3];
static unsigned next_tcp_port;

static void found(const char *name,const ip_addr_t *addr,void *arg)
{
    (void)name;
    unsigned id=(unsigned)arg;
    struct endpoint_client *c=&clients[id&3];
    if (c->generation==(id>>2) && c->state==1) {
        c->ip=addr?addr->addr:0;
        c->state=addr?2:4;
    }
}

static void lost(void *arg,err_t err)
{
    (void)err;
    struct endpoint_client *c=arg;
    c->tcp=NULL;
    c->state=4;
}

static err_t received(void *arg,struct tcp_pcb *pcb,struct pbuf *p,err_t err)
{
    (void)pcb;
    (void)err;
    struct endpoint_client *c=arg;
    if (!p) { c->state=3; return ERR_OK; }
    if (p->tot_len>sizeof c->bytes-c->count) return ERR_MEM;
    c->count+=pbuf_copy_partial(p,c->bytes+c->count,p->tot_len,0);
    pbuf_free(p);
    return ERR_OK;
}

static void datagram(void *arg,struct udp_pcb *pcb,struct pbuf *p,
                     const ip_addr_t *ip,u16_t port)
{
    (void)pcb; (void)ip; (void)port;
    struct endpoint_client *c=arg;
    if (!c->count && p->tot_len<=128)
        c->count=pbuf_copy_partial(p,c->bytes,p->tot_len,0);
    pbuf_free(p);
}

static err_t opened(void *arg,struct tcp_pcb *pcb,err_t err)
{
    (void)pcb;
    ((struct endpoint_client *)arg)->state=err?4:2;
    return ERR_OK;
}

static void release(struct endpoint_client *c)
{
    if (c->tcp) {
        tcp_arg(c->tcp,NULL);
        tcp_err(c->tcp,NULL);
        tcp_recv(c->tcp,NULL);
        if (c->state==1 || tcp_close(c->tcp)!=ERR_OK) tcp_abort(c->tcp);
    }
    if (c->udp) udp_remove(c->udp);
    unsigned generation=(c->generation+1)&0x3fffffff;
    memset(c,0,sizeof *c);
    c->generation=generation;
}

/* w: operation, slot, IPv4/length, port, 128 payload bytes. */
static void client(unsigned *w)
{
    unsigned op=w[0], id=w[1], n=w[2];
    unsigned char *b=(void *)(w+4);
    w[0]=4;
    if (id>=3) return;
    struct endpoint_client *c=&clients[id];
    ip_addr_t ip={n};
    if (op==6) release(c);
    else if (op==1 && !c->state) {
        b[95]=0;
        c->state=1;
        err_t e=dns_gethostbyname((char *)b,&ip,found,(void *)((c->generation<<2)|id));
        if (e==ERR_OK) { c->ip=ip.addr; c->state=2; }
        else if (e!=ERR_INPROGRESS) c->state=4;
    } else if ((op==2 || op==3) && !c->state && id<2 && w[3] && w[3]<=65535) {
        c->state=4;
        if (op==2 && (c->tcp=tcp_new())) {
            tcp_arg(c->tcp,c);
            tcp_err(c->tcp,lost);
            tcp_recv(c->tcp,received);
            if (!tcp_bind(c->tcp,IP_ADDR_ANY,43002+(next_tcp_port++%64)) &&
                !tcp_connect(c->tcp,&ip,w[3],opened)) c->state=1;
        } else if (op==3 && (c->udp=udp_new())) {
            if (!udp_bind(c->udp,IP_ADDR_ANY,43000+id) && !udp_connect(c->udp,&ip,w[3])) {
                udp_recv(c->udp,datagram,c);
                c->state=2;
            }
        }
    } else if (op==4 && c->state==2 && n && n<=128) {
        err_t e=ERR_MEM;
        if (c->tcp) {
            e=tcp_write(c->tcp,b,n,TCP_WRITE_FLAG_COPY);
            if (!e) tcp_output(c->tcp);
        } else if (c->udp) {
            struct pbuf *p=pbuf_alloc(PBUF_TRANSPORT,n,PBUF_RAM);
            if (p) { pbuf_take(p,b,n); e=udp_send(c->udp,p); pbuf_free(p); }
        }
        if (e) { w[0]=e==ERR_MEM?1:4; return; }
    } else if (op==8 || op==9) {
        /* Generic TCP delay option. 0 disables Nagle, 1 enables it.
         * Return actual PCB state, not an echo of the requested value.
         * Refuse non-TCP, disconnected and unknown options unchanged. */
        if (id>=2 || !c->tcp || c->state!=2 || n!=0 ||
            (op==8 && w[3]>1)) return;
        if (op==8) {
            if (w[3]) tcp_nagle_enable(c->tcp);
            else tcp_nagle_disable(c->tcp);
        }
        w[0]=2;
        w[2]=tcp_nagle_disabled(c->tcp)?0:1;
        return;
    }
    w[0]=c->state;
    w[2]=c->ip;
    if (op==5) {
        n=c->count>128?128:c->count;
        w[2]=n;
        if (n) {
            w[0]=2;
            memcpy(b,c->bytes,n);
            c->count-=n;
            for (unsigned i=0;i<c->count;i++) c->bytes[i]=c->bytes[i+n];
            if (c->tcp) tcp_recved(c->tcp,n);
        }
    }
}
