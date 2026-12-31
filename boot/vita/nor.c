/* SC6531E SFC0, CS0, 1-1-1 transactions. See fpdoom/sfc.c for controller
 * command packing. Run entirely in RAM with IRQ/FIQ masked and no XIP peers. */
#include "board.h"
#ifdef PIOS_USB_INSTALL
#include "recovery/recovery_ui.h"
#endif
#include "vendor/fpdoom/fpdoom/sfc.h"

#include "sfc_poll.h"
#include "sr_volatile.h"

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
#include "sfc_command.h"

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
    static const unsigned offsets[]={0,36,SLOT_BASE,SLOT_BASE+SLOT_SIZE,0x3ffffc};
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
#ifdef PIOS_NOR_V2
    if(!vita_v2_layout((const volatile uint32_t *)NOR_MAP)) return -1;
#endif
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

/* Volatile protection is restored after every operation. The experimental
 * v2 A profile assumes SEC=1, TB=1, BP=001 protects sector zero. It has
 * only been modeled. The production layout never selects that profile. */
static unsigned write_status(unsigned bank)
{
    if (!baseline) return 0;
#ifdef PIOS_NOR_V2
    return bank ? 0x34 : 0x64;
#else
    return bank ? baseline : 0x34;
#endif
}

static int finish(unsigned bank,int rc)
{
    unsigned actual;
    if(rc || write_status(bank)!=baseline){
        /* Never follow an uncertain WREN with WRSR. Wait for idle, clear
         * both latches, then verify WEL and BUSY before volatile enable. */
        if(wait_ready(&actual) || send_status(4,0) || wait_ready(&actual) ||
           (actual&3)){
            enabled=0;
            return -1;
        }
        if(write_status(bank)!=baseline && actual==write_status(bank)){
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
    unsigned status=write_status(bank);
    if(status!=baseline && (volatile_sr1(status) || check_status(status)))
        return finish(bank,-1);
    return 0;
}

static int mutate(unsigned op,unsigned addr,const uint8_t *p,unsigned n)
{
    if (addr<SLOT_BASE || addr>=SLOT_BASE+2*SLOT_SIZE) return -1;
    unsigned expected=write_status(addr>=SLOT_BASE+SLOT_SIZE);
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
    rc=finish(bank,rc);
#ifdef PIOS_USB_INSTALL
    if(!rc) recovery_programmed(bank,addr-start+off);
#endif
    return rc;
}

int nor_erase(unsigned bank)
{
    if (!enabled || bank>1 || begin(bank)) return -1;
    int rc=0;
#ifdef PIOS_USB_INSTALL
    recovery_erased(bank,0);
#endif
    /* Invalidate the commit sector first. */
    for(unsigned end=SLOT_SIZE; end; end-=4096){
        if(mutate(0x20,SLOT_BASE+bank*SLOT_SIZE+end-4096,0,0)){
            rc=-1;
            break;
        }
#ifdef PIOS_USB_INSTALL
        recovery_erased(bank,SLOT_SIZE-end+4096);
#endif
    }
    invalidate(SLOT_BASE+bank*SLOT_SIZE,SLOT_SIZE);
    return finish(bank,rc);
}

#ifdef PIOS_NOR_BOOT
/* NULL data selects a sector erase. A zero length only probes the chip. */
int flash_command(unsigned bank,unsigned off,const uint8_t *data,unsigned len)
{
    if(!len) return nor_probe();
    if(data) return len<=AB_PAGE ? nor_program(bank,off,data,len) : -1;
    if(!enabled || bank>1 || len!=4096 || off>=SLOT_SIZE || off%4096 ||
       begin(bank)) return -1;
    unsigned addr=SLOT_BASE+bank*SLOT_SIZE+off;
    int rc=mutate(0x20,addr,0,0);
    invalidate(addr,4096);
    return finish(bank,rc);
}
#endif
