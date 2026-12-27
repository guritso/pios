/* RAM-only protection experiment on the stock VITA IV. No array commands,
 * no ordinary Write Enable. Do not link into the regular USB or NOR OS. */
#include "board.h"
#include "sfc.h"
#include "sfc_poll.h"

static int send_status(unsigned op, unsigned value)
{
    if(op!=0x50 && op!=4 && !(op==1 && (value==0x34 || value==0x38))) return -1;
    sfc_base_t *s=SFC_BASE;
    unsigned mask=sfc_poll_begin(), saved=s->cmd_set;
    s->tbuf_clr=1;
    s->cmd_set=saved&~31u;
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
    s->cmd_set=saved;
    sfc_poll_end(mask);
    return timeout?0:-1;
}

typedef int (*read_fn)(unsigned,unsigned,unsigned *,unsigned);
static unsigned status(read_fn read)
{
    unsigned a,b;
    if(read(5,0,&a,0) || read(0x35,0,&b,0)) return ~0u;
    return (a>>24) | ((b>>24)<<8);
}

static int change(unsigned sr1)
{
    if(send_status(0x50,0)) return -1;
    return send_status(1,sr1);
}

__attribute__((used,noinline))
int sr_trial(read_fn read, unsigned *results)
{
    unsigned id,again;
    results[0]=results[1]=results[2]=~0u;
    if(REG32(NOR_MAP)!=0xe59ff01c || REG32(NOR_MAP+36)!=0x869cc ||
       read(0x9f,0,&id,0) || read(0x9f,0,&again,0) ||
       (id>>8)!=0xef4016 || (again>>8)!=0xef4016 ||
       (results[0]=status(read))!=0x238 || status(read)!=0x238) return -1;
    int failed=change(0x34);
    results[1]=status(read);
    /* Do not print or wait for the USB host while protection is reduced. */
    if(results[1]!=0x238){
        if(send_status(4,0) || change(0x38)) failed=1;
    }
    if(send_status(4,0)) failed=1;
    results[2]=status(read);
    if(results[2]!=0x238 || status(read)!=0x238) return -2;
    return !failed && results[1]==0x234 ? 0 : -3;
}
