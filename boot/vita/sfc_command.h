#pragma once
/* CS0 software transaction from RAM. Caller owns serialization. */
static int command(uint8_t opcode, unsigned address, unsigned bytes,
                   const uint8_t *src, unsigned n, uint32_t *result)
{
    sfc_base_t *const s=SFC_BASE;
    struct sfc_saved saved;
    sfc_poll_begin(&saved);
    for (unsigned i=0;i<3;i++) s->type_info[i]=0;
    s->cmd[0]=opcode;
    s->type_info[0]=SFC_TYPEINFO(1,1,WRITE,0);
    if (bytes) {
        s->cmd[1]=address;
        s->type_info[0]|=SFC_TYPEINFO(1,bytes,WRITE,1)<<8;
    }
    if (src) {
        for (unsigned k=2;n;k++) {
            unsigned count=n>4?4:n;
            uint32_t word=0;
            for(unsigned i=0;i<count;i++) word|=(uint32_t)*src++ << (8*i);
            s->cmd[k]=word;
            s->type_info[k/4]|=(uint32_t)SFC_TYPEINFO(1,count,WRITE,0)<<(8*(k%4));
            n-=count;
        }
    } else if (result) {
        s->cmd[7]=0;
        s->type_info[1]=(uint32_t)SFC_TYPEINFO(1,n,READ,0)<<24;
    }
    s->int_clr=1;
    s->soft_req|=1;
    unsigned timeout=100000;
    while (!(s->status&1) && --timeout) {}
    if (timeout && result) *result=s->cmd[7];
    sfc_poll_end(&saved);
    return timeout?0:-1;
}
