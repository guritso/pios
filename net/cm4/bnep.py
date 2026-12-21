"""Attach the CM4 control queue to the pinned BTstack PANU implementation."""
from pathlib import Path

s = Path('../build-pan-src/btstack/src/classic/bnep.c').read_text()

def insert(anchor, text):
    global s
    if s.count(anchor) != 1:
        raise ValueError(anchor)
    s = s.replace(anchor, text + '\n' + anchor)

insert('static int bnep_send_connection_request(bnep_channel_t *channel,', '''
extern int cm4_control(unsigned, unsigned, const uint8_t *, unsigned);
extern void cm4_closed(unsigned);
extern int cm4_input(const uint8_t *,unsigned);''')
insert('    btstack_linked_list_remove( &bnep_channels, (btstack_linked_item_t *) channel);',
       '    cm4_closed(channel->l2cap_cid);')
send = '            bnep_send_connection_request(channel, channel->uuid_source, channel->uuid_dest);'
assert s.count(send)==1
s=s.replace(send,'''            uint8_t ids[4];
            big_endian_store_16(ids,0,channel->uuid_dest);
            big_endian_store_16(ids,2,channel->uuid_source);
            if (!cm4_control(channel->l2cap_cid,5,ids,4))
                bnep_send_connection_request(channel, channel->uuid_source, channel->uuid_dest);''')
insert('    bnep_type = BNEP_TYPE(packet[pos]);','''
    if (channel->state==BNEP_CHANNEL_STATE_CONNECTED && cm4_input(packet,size)) return;''')
insert('        uint8_t bnep_control_type = packet[0];','''
        unsigned bytes;
        switch (packet[0]) {
        case 0: bytes=2; break;
        case 1: bytes=size>=2 ? 2+2*packet[1] : size; break;
        case 3: case 5: bytes=size>=3 ? 3+big_endian_read_16(packet,1) : size; break;
        case 2: case 4: case 6: bytes=3; break;
        default: bytes=1; break;
        }
        if (bytes>size) bytes=size;
        if (is_extension && bytes!=size) return BNEP_CONTROL_PACKET_INVALID;
        if (cm4_control(channel->l2cap_cid,is_extension?7:6,packet,bytes)) {
            *consumed=bytes;
            return BNEP_CONTROL_PACKET_PROCESSED;
        }''')
Path('cm4_bnep.c').write_text(s + '\n#include "bnep_apply.inc"\n')
