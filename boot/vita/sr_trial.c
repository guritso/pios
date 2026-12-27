/* RAM-only protection experiment on the stock VITA IV. No array commands,
 * no ordinary Write Enable. Do not link into the regular USB or NOR OS. */
#include "board.h"
#include "sfc.h"
#include "sfc_poll.h"

#include "sr_volatile.h"

typedef int (*read_fn)(unsigned,unsigned,unsigned *,unsigned);
static unsigned status(read_fn read)
{
    unsigned a,b;
    if(read(5,0,&a,0) || read(0x35,0,&b,0)) return ~0u;
    return (a>>24) | ((b>>24)<<8);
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
    int failed=volatile_sr1(0x34);
    results[1]=status(read);
    /* Do not print or wait for the USB host while protection is reduced. */
    if(results[1]!=0x238){
        if(send_status(4,0) || volatile_sr1(0x38)) failed=1;
    }
    if(send_status(4,0)) failed=1;
    results[2]=status(read);
    if(results[2]!=0x238 || status(read)!=0x238) return -2;
    return !failed && results[1]==0x234 ? 0 : -3;
}
