/* SC6531E SFC0, CS0, 1-1-1 transactions. See fpdoom/sfc.c for controller
 * command packing. Run entirely in RAM with IRQ/FIQ masked and no XIP peers. */
#include "board.h"
#include "vendor/fpdoom/fpdoom/sfc.h"

#include "sfc_poll.h"
#include "sr_volatile.h"

static sfc_base_t *const s = SFC_BASE;
static unsigned enabled, baseline;

/* Drop stale read-only mappings before ab_install_stream verifies the bank.
 * The reset stage runs uncached. The kernel maps NOR cacheable. */
static void invalidate(unsigned addr, unsigned size)
{
#ifdef PIOS_NOR_BOOT
    extern void invalidate_marker(uint32_t);
    unsigned end=NOR_MAP+addr+size;
    for(unsigned p=(NOR_MAP+addr)&~511u;p<end;p+=512)
        invalidate_marker(p);
#else
    (void)addr; (void)size;
#endif
}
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

static int wait_ready(unsigned *value)
{
    for(unsigned i=0;i<100000;i++){
        uint32_t sr;
        if(command(5,0,0,0,1,&sr)) return -1;
        if(!(sr & (1u<<24))){
            *value=sr>>24;
            return 0;
        }
    }
    return -1;
}

static int idle(unsigned expected)
{
    unsigned actual;
    return wait_ready(&actual) || actual!=expected ? -1 : 0;
}

static int check_status(unsigned expected)
{
    uint32_t sr2;
    return idle(expected) || command(0x35,0,0,0,1,&sr2) || (sr2>>24)!=2 ? -1 : 0;
}

/* EF4016 alone does not establish the revision or protection layout. */
static int matching_reads(void)
{
    static const unsigned offsets[]={0,36,SLOT_BASE,2*SLOT_BASE,0x3ffffc};
    for(unsigned i=0;i<sizeof offsets/sizeof *offsets;i++){
        unsigned addr=offsets[i];
        uint32_t word,fast;
        if(command(3,addr,3,0,4,&word) || command(11,addr<<8,4,0,4,&fast) ||
           word!=fast || __builtin_bswap32(word)!=REG32(NOR_MAP+addr)) return -1;
    }
    return 0;
}

int nor_probe(void)
{
    uint32_t id,repeat,sr2,magic,head,ptr,features,density,pg;
    enabled=0;
    if(wait_ready(&baseline) || (baseline!=0 && baseline!=0x38) || command(0x9f,0,0,0,3,&id) || (id>>8)!=0xef4016 ||
       command(0x9f,0,0,0,3,&repeat) || (repeat>>8)!=(id>>8) ||
       command(0x35,0,0,0,1,&sr2) || (sr2>>24)!=2 ||
       matching_reads() || parameter(0,&magic)) return -1;
    if(magic==0xffffffffu){
        /* Only accept the board-specific legacy profile on a PiOS layout.
         * A malformed or contradictory SFDP table must still fail. */
        if(REG32(NOR_MAP)!=0xe59ff01c || REG32(NOR_MAP+36)!=0x381000 ||
           parameter(0,&repeat) || repeat!=magic) return -1;
        enabled=1;
        return 0;
    }
    if(baseline || magic!=0x50444653 || parameter(8,&head) ||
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

/* Only the installed VITA layout without SFDP accepts SR1=38h.
 * Bank B lies above the protected half. For A, leave the first MiB
 * protected and restore the original status before returning to the caller. */
static int finish(unsigned bank,int rc)
{
    unsigned actual;
    if(rc || (baseline && !bank)){
        /* Never follow an uncertain WREN with WRSR. Wait for idle, clear
         * both latches, then verify WEL and BUSY before volatile enable. */
        if(wait_ready(&actual) || send_status(4,0) || wait_ready(&actual) ||
           (actual&3)){
            enabled=0;
            return -1;
        }
        if(baseline && !bank && actual==0x34){
            if(volatile_sr1(0x38) || send_status(4,0)) rc=-1;
        }
    }
    if(check_status(baseline) || check_status(baseline)) rc=-1;
    if(rc) enabled=0;
    return rc;
}

static int begin(unsigned bank)
{
    if(check_status(baseline)) return -1;
    if(baseline && !bank && (volatile_sr1(0x34) || check_status(0x34)))
        return finish(bank,-1);
    return 0;
}

static int mutate(unsigned op,unsigned addr,const uint8_t *p,unsigned n)
{
    unsigned expected=baseline && addr<2*SLOT_SIZE ? 0x34 : baseline;
    if (idle(expected) || command(6,0,0,0,0,0) || idle(expected|2) ||
        command(op,addr,3,p,n,0)) return -1;
    for(unsigned i=0;i<8192;i++) __asm__ volatile("nop");
    return idle(expected);
}

int nor_program(unsigned bank,uint32_t off,const uint8_t *data,uint32_t size)
{
    if (!enabled || bank>1 || !data || !size || off>=SLOT_SIZE ||
        size>SLOT_SIZE-off || begin(bank)) return -1;
    unsigned addr=SLOT_BASE+bank*SLOT_SIZE+off;
    unsigned start=addr;
    int rc=0;
    while(size){
        unsigned n=256-(addr&255);
        if(n>32)n=32;
        if(n>size)n=size;
        if(mutate(2,addr,data,n)){ rc=-1; break; }
        data+=n;addr+=n;size-=n;
    }
    invalidate(start,addr-start+size);
    return finish(bank,rc);
}

int nor_erase(unsigned bank)
{
    if (!enabled || bank>1 || begin(bank)) return -1;
    int rc=0;
    /* Invalidate the commit sector first. */
    for(unsigned end=SLOT_SIZE; end; end-=4096){
        if(mutate(0x20,SLOT_BASE+bank*SLOT_SIZE+end-4096,0,0)){
            rc=-1;
            break;
        }
    }
    invalidate(SLOT_BASE+bank*SLOT_SIZE,SLOT_SIZE);
    return finish(bank,rc);
}
