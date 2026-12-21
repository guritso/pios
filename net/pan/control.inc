/* Control messages share the single-flight lane, never a second HCI path.
 * Hold IDs and copies only; a BTstack channel may disappear in a callback. */

struct control_job {
    unsigned cid, generation, kind, size, words[36], sent;
};
static struct control_job controls[8];
static unsigned ctrl_head, ctrl_depth, ctrl_cid, link_generation, ctrl_count, ctrl_errors;
extern int cm4_apply(unsigned cid,unsigned action,const unsigned char *request,
                     unsigned size,unsigned char *reply);

void cm4_closed(unsigned cid)
{
    if (!cid || cid!=ctrl_cid) return;
    ctrl_cid=ctrl_depth=ctrl_head=0;
    /* Never free a slot the controller could still be writing. */
    if (pending_mode) pending_mode=RETIRING;
    started=bound=stack_more=consumed=front=depth=outframe.n=active_call=0;
    memset(calls,0,sizeof calls);
    if (dns_done) {
        dns_found_callback cb=dns_done;
        dns_done=NULL;
        cb(dns_name,NULL,dns_arg);
    }
}

int cm4_control(unsigned cid,unsigned kind,const uint8_t *data,unsigned size)
{
    if (platform!=VITA_BOARD || expired || errors_icmp) return 0;
    if (kind==5 && !ctrl_cid) {
        if (!++link_generation) ++link_generation;
        ctrl_cid=cid;
        stack_fenced=0;
    }
    if (!cid || cid!=ctrl_cid) return 0;
    if (ctrl_depth==8) { ctrl_errors++; return 1; }
    struct control_job *q=&controls[(ctrl_head+ctrl_depth++)%8];
    *q=(struct control_job){.cid=cid,.generation=link_generation,.kind=kind};
    q->size=size>144?144:size;
    memcpy(q->words,data,q->size);
    return 1;
}

static void control_tick(void)
{
    unsigned now=sys_now();
    if (pending_mode==RETIRING) {
        if (!guards_ok()) errors_icmp++;
        else if (slot_icmp->reply!=submitted) {
            if (now-sent_at<500) return;
            expired++;
        }
        pending_mode=0;
    }
    if (!ctrl_depth || (pending_mode && pending_mode!=CONTROL_PENDING)) return;
    struct control_job *q=&controls[ctrl_head];
    if (q->cid!=ctrl_cid || q->generation!=link_generation) return;
    if (expired || errors_icmp || submitted==~0u || !guards_ok()) {
        ctrl_errors++;
        /* stack_tick owns live DHCP handoff on a lane fault. */
        if (!connected) stack_fenced=1;
        if (!expired && !errors_icmp) errors_icmp++;
        ctrl_depth=0;
        pending_mode=0;
        return;
    }
    if (!q->sent) {
        slot_icmp->op=0x26;
        slot_icmp->epoch=q->generation;
        slot_icmp->size=q->size;
        slot_icmp->pad[1]=q->kind;
        for (unsigned i=0;i<(q->size+3)/4;i++) {
            if (i<14) slot_icmp->data[i]=q->words[i];
            else slot_icmp->tail[i-14]=q->words[i];
        }
        q->sent=1;
        pending_mode=CONTROL_PENDING;
        sent_at=now;
        slot_icmp->request=++submitted;
        return;
    }
    if (slot_icmp->reply!=submitted) {
        if (now-sent_at>=500) expired++;
        return;
    }
    unsigned reply[2]={slot_icmp->data[0],slot_icmp->data[1]};
    unsigned action=slot_icmp->result;
    unsigned generation=q->generation;
    int rc=cm4_apply(q->cid,action,(const uint8_t *)q->words,q->size,(uint8_t *)reply);
    if (!ctrl_depth || generation!=link_generation) return;
    if (rc==BTSTACK_ACL_BUFFERS_FULL && now-sent_at<1000) return;
    if (rc) ctrl_errors++;
    ctrl_count++;
    ctrl_head=(ctrl_head+1)%8;
    ctrl_depth--;
    pending_mode=0;
}
