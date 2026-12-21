/* Compiled in the pinned BTstack translation unit. Mirror validated
 * filters for host traffic and deliver state changes via normal events. */
int cm4_apply(unsigned cid,unsigned result,const uint8_t *req,unsigned size,uint8_t *reply)
{
    bnep_channel_t *c=bnep_channel_for_l2cap_cid(cid);
    unsigned action=result&255, n=result>>8;
    if (!c) return -1;
    if (!action) return 0;
    if (action==4) { bnep_channel_finalize(c); return 0; }
    if (action==2 || action==3) {
        if (c->state!=BNEP_CHANNEL_STATE_WAIT_FOR_CONNECTION_RESPONSE) return -1;
        if (action==2) {
            c->state=BNEP_CHANNEL_STATE_CONNECTED;
            bnep_channel_stop_timer(c);
            bnep_emit_open_channel_complete(c,ERROR_CODE_SUCCESS,0);
        } else {
            bnep_emit_open_channel_complete(c,BNEP_SETUP_CONNECTION_ERROR,n);
            if (bnep_channel_for_l2cap_cid(cid)==c) bnep_channel_finalize(c);
        }
        return 0;
    }
    if ((n!=3 && n!=4 && n!=7) || reply[0]!=1) return -1;
    if (action==5 || action==6) {
        unsigned stride=action==5?4:12;
        if (size<3 || (size-3)%stride || size-3!=big_endian_read_16(req,1)) return -1;
        unsigned count=(size-3)/stride;
        if (action==5) {
            if (count>MAX_BNEP_NETFILTER) return -1;
            for (unsigned i=0;i<count;i++) {
                c->net_filter[i].range_start=big_endian_read_16(req,3+4*i);
                c->net_filter[i].range_end=big_endian_read_16(req,5+4*i);
            }
            c->net_filter_count=count;
        } else {
            if (count>MAX_BNEP_MULTICAST_FILTER) return -1;
            for (unsigned i=0;i<count;i++) {
                memcpy(c->multicast_filter[i].addr_start,req+3+12*i,6);
                memcpy(c->multicast_filter[i].addr_end,req+9+12*i,6);
            }
            c->multicast_filter_count=count;
        }
    } else if (action!=1) return -1;
    if (!l2cap_can_send_packet_now(cid)) return BTSTACK_ACL_BUFFERS_FULL;
    return l2cap_send(cid,reply,n);
}
int cm4_send(uint16_t cid, uint8_t *p, uint16_t n)
{
    bnep_channel_t *c=bnep_channel_for_l2cap_cid(cid);
    if (!c || c->state!=BNEP_CHANNEL_STATE_CONNECTED || n<3) return 1;
    unsigned t=p[0], h=t==0?15:t==2?3:9;
    if (t==1 || t>4 || n<h || n-h>c->max_frame_size_outgoing) return 1;
    uint16_t proto=big_endian_read_16(p,h-2);
    if ((proto!=0x0800 && proto!=0x0806) || !bnep_filter_protocol(c,proto) ||
        !bnep_filter_multicast(c,t==0||t==4?p+1:c->remote_addr)) return 1;
    if (!l2cap_can_send_packet_now(cid)) return BTSTACK_ACL_BUFFERS_FULL;
    return l2cap_send(cid,p,n);
}
