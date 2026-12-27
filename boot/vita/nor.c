/* SC6531E SFC0, CS0, 1-1-1 transactions. See fpdoom/sfc.c for controller
 * command packing. Run entirely in RAM with IRQ/FIQ masked and no XIP peers. */
#include "board.h"
#include "vendor/fpdoom/fpdoom/sfc.h"

#include "sfc_poll.h"

static sfc_base_t *const s = SFC_BASE;
static unsigned enabled;
static int command(uint8_t opcode, unsigned address, unsigned bytes,
                   const uint8_t *src, unsigned n, uint32_t *result)
{
    unsigned mask=sfc_poll_begin();
    uint32_t saved=s->cmd_set;
    s->tbuf_clr=1;
    s->cmd_set=saved & ~31u;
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
    s->cmd_set=saved;
    sfc_poll_end(mask);
    return timeout?0:-1;
}

static int parameter(uint32_t addr,uint32_t *value)
{
    uint32_t raw;
    if (command(0x5a,addr<<8,4,0,4,&raw)) return -1;
    *value=__builtin_bswap32(raw);
    return 0;
}

static int idle(unsigned expected)
{
    for(unsigned i=0;i<100000;i++){
        uint32_t sr;
        if(command(5,0,0,0,1,&sr)) return -1;
        if(!(sr & (1u<<24))) return (sr>>24)==expected?0:-1;
    }
    return -1;
}

/* Refuse unknown geometry. Never unlock block protection or change status. */
int nor_probe(void)
{
    uint32_t id,magic,head,ptr,features,density,pg;
    enabled=0;
    if(idle(0) || command(0x9f,0,0,0,3,&id) || !(id>>8) || (id>>8)==0xffffff ||
       parameter(0,&magic) || magic!=0x50444653 || parameter(8,&head) ||
       (head&0xff) || ((head>>16)&255)!=1 || (head>>24)<11 ||
       parameter(12,&ptr) || (ptr>>24)!=255) return -1;
    ptr&=0xffffff;
    if(ptr>0xffffd3 || parameter(ptr,&features) ||
       (features&0xff03)!=0x2001 || ((features>>17)&3)>1 ||
       parameter(ptr+4,&density) || density!=0x1ffffff ||
       parameter(ptr+40,&pg) || ((pg>>4)&15)!=8) return -1;
    enabled=1;
    return 0;
}

static int mutate(unsigned op,unsigned addr,const uint8_t *p,unsigned n)
{
    if (idle(0) || command(6,0,0,0,0,0) || idle(2) ||
        command(op,addr,3,p,n,0)) return -1;
    /* A read immediately after the last command bit can see stale WIP. */
    for(unsigned i=0;i<8192;i++) __asm__ volatile("nop");
    return idle(0);
}

int nor_program(unsigned bank,uint32_t off,const uint8_t *data,uint32_t size)
{
    if (!enabled || bank>1 || !data || !size || off>=SLOT_SIZE ||
        size>SLOT_SIZE-off) return -1;
    unsigned addr=SLOT_BASE+bank*SLOT_SIZE+off;
    while(size){
        unsigned n=256-(addr&255);
        if(n>32)n=32;
        if(n>size)n=size;
        if(mutate(2,addr,data,n)) return -1;
        data+=n;addr+=n;size-=n;
    }
    return 0;
}

int nor_erase(unsigned bank)
{
    if (!enabled || bank>1) return -1;
    /* Invalidate the commit sector first. */
    for(unsigned end=SLOT_SIZE; end; end-=4096)
        if(mutate(0x20,SLOT_BASE+bank*SLOT_SIZE+end-4096,0,0)) return -1;
    return 0;
}
