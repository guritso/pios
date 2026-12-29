/* Shared with the RAM trial. Call only with WEL clear and an idle chip.
 * Requires board.h, sfc.h and sfc_poll.h. */
#pragma once

static int send_status(unsigned op, unsigned value)
{
    if(op!=0x50 && op!=4 && !(op==1 && (value==0x34 || value==0x38
#if defined(PIOS_NOR_V2) || defined(PIOS_SR_SECTOR_TEST)
        || value==0x64
#endif
        ))) return -1;
    sfc_base_t *s=SFC_BASE;
    struct sfc_saved saved;
    sfc_poll_begin(&saved);
    s->cmd[0]=op;
    s->type_info[0]=SFC_TYPEINFO(1,1,WRITE,0);
    if(op==1){
        /* Legacy two-byte WRSR. Preserve the observed QE bit in SR2. */
        s->cmd[1]=value;
        s->cmd[2]=2;
        s->type_info[0]|=SFC_TYPEINFO(1,1,WRITE,0)<<8 |
                         SFC_TYPEINFO(1,1,WRITE,0)<<16;
    }
    s->type_info[1]=s->type_info[2]=0;
    s->int_clr=1;
    s->soft_req=1;
    unsigned timeout=100000;
    while(!(s->status&1) && --timeout){}
    /* BUSY stays low during the volatile refresh interval. Keep CS high
     * well beyond tSHSL2 before returning to memory-mapped reads. */
    for(unsigned i=0;i<8192;i++) __asm__ volatile("nop");
    sfc_poll_end(&saved);
    return timeout?0:-1;
}

static int volatile_sr1(unsigned sr1)
{
    if(send_status(0x50,0)) return -1;
    return send_status(1,sr1);
}
