/* Dedicated USB RAM image. Only one page-program destination and one
 * sector-erase destination. No status writes or slot installer. */
#include "board.h"
#include "sfc.h"
#include "sfc_poll.h"
#include "crypto/monocypher.h"
#include "sfc_command.h"

#define BLOCK 0x390000u
#define TARGET 0x393000u
#define NOR_SIZE 0x400000u
_Static_assert(TARGET>=BLOCK && TARGET+4096<=BLOCK+65536 && !(TARGET&4095),
               "scratch sector must fit erased block");

static const uint8_t pattern[32]={
    0x56,0x49,0x54,0x41,0x5a,0xa5,0x00,0xff,0x10,0x20,0x40,0x80,0x01,0x02,0x04,0x08,
    0xf0,0x0f,0x33,0xcc,0x55,0xaa,0x81,0x7e,0x12,0x34,0x56,0x78,0x87,0x65,0x43,0x21
};

static int state(unsigned expected)
{
    uint32_t a,b;
    return command(5,0,0,0,1,&a) || a>>24!=expected ||
           command(0x35,0,0,0,1,&b) || b>>24!=2;
}

static int check_sector(int programmed)
{
    for(unsigned off=0;off<4096;off+=4){
        uint32_t actual;
        if(command(3,TARGET+off,3,0,4,&actual)) return -1;
        for(unsigned j=0;j<4;j++){
            unsigned expected=programmed && off+j<sizeof pattern ? pattern[off+j] : 255;
            if(((actual>>(24-8*j))&255)!=expected) return -1;
        }
    }
    return 0;
}

/* Always poll until idle, including after an ambiguous command completion.
 * Never erase after an unconfirmed program or retry an ambiguous erase. */
static int transfer(int erase)
{
    if(state(0x38)) return -1;
    int failed=command(6,0,0,0,0,0) || state(0x3a);
    if(!failed){
        failed=erase ? command(0x20,TARGET,3,0,0,0) :
                       command(2,TARGET,3,pattern,sizeof pattern,0);
    }
    for(unsigned i=0;i<8192;i++) __asm__ volatile("nop");
    for(unsigned i=0;i<500000;i++){
        uint32_t sr;
        if(command(5,0,0,0,1,&sr)) return -1;
        if(sr & (1u<<24)) continue;
        if(command(4,0,0,0,0,0) || state(0x38)) return -1;
        return failed ? -1 : 0;
    }
    return -1;
}

extern void trial_invalidate(void);
__attribute__((used,noinline))
int sector_trial(uint8_t *hashes)
{
    uint32_t id,again;
    trial_invalidate();
    if(REG32(NOR_MAP)!=0xe59ff01c) return -11;
    if(REG32(NOR_MAP+36)!=0x869cc) return -12;
    if(command(0x9f,0,0,0,3,&id) || command(0x9f,0,0,0,3,&again)) return -13;
    if(id>>8!=0xef4016 || again>>8!=0xef4016) return -14;
    if(state(0x38)) return -15;
    for(unsigned off=0;off<65536;off+=4)
        if(REG32(NOR_MAP+BLOCK+off)!=0xffffffffu) return -2;
    if(check_sector(0)) return -3;
    trial_invalidate();
    if(REG32(NOR_MAP)!=0xe59ff01c || REG32(NOR_MAP+36)!=0x869cc) return -16;
    crypto_blake2b(hashes,32,(const uint8_t *)NOR_MAP,NOR_SIZE);
    if(transfer(0)) return -4;
    if(check_sector(1)) return -5;
    if(transfer(1)) return -6;
    if(check_sector(0) || state(0x38)) return -7;
    trial_invalidate();
    crypto_blake2b(hashes+32,32,(const uint8_t *)NOR_MAP,NOR_SIZE);
    return crypto_verify32(hashes,hashes+32) ? -8 : 0;
}
