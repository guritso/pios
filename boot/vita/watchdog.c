#include "board.h"

/* SC6531E ADI, watchdog reset mode. Analog offsets follow the board's
 * 0x1040 watchdog mapping, not the generic block offset in section 5.13. */
enum { BASE=0x82001000u, LOAD=0x40, CTRL=0x48, RAW=0x50, LOCK=0x60 };
static int fifo(unsigned mask, unsigned value)
{
    for (unsigned n=0;n<100000;n++)
        if ((REG32(0x82000004)&mask)==value) return 0;
    return -1;
}
static int read16(unsigned reg)
{
    if (fifo(1<<21,1<<21)) return -1;
    REG32(0x82000008)=reg;
    for(unsigned n=0;n<100000;n++){
        unsigned x=REG32(0x8200000c);
        if (!(x>>31)) return (x>>16)==reg ? (int)(x&65535) : -1;
    }
    return -1;
}
static int write16(unsigned reg,unsigned val)
{
    if(fifo(1<<22,0)) return -1;
    REG32(BASE+reg)=val;
    return fifo(1<<21,1<<21);
}
static int gate(unsigned reg,unsigned bits)
{
    int old=read16(reg);
    if(old<0 || write16(reg,old|bits)) return -1;
    int now=read16(reg);
    return now>=0 && ((unsigned)now&bits)==bits ? 0 : -1;
}
int boot_watchdog(int enable)
{
    if(gate(0x408,4) || gate(0x410,5) || write16(LOCK,0xe551)) return -1;
    int rc=-1;
    if(write16(CTRL,0) || read16(CTRL)!=0) goto out;
    if(enable){
        /* 60 seconds at 32768 Hz. LOAD_LOW latches both halves. */
        if(write16(CTRL,12) || write16(LOAD+4,enable==2 ? 1 : 30) || write16(LOAD,0)) goto out;
        unsigned i;
        for(i=0;i<10000;i++){
            int flags=read16(RAW);
            if(flags<0) goto out;
            if(!(flags&16)) break;
        }
        if(i==10000 || write16(CTRL,14) || read16(CTRL)!=14) goto out;
    }
    rc=0;
out:
    return write16(LOCK,0x1aae) ? -1 : rc;
}

#ifdef PIOS_NOR_BOOT
/* Keep counting even if the refresh transaction fails halfway through. */
__attribute__((used,noinline))
int watchdog_refresh(void)
{
    if (read16(CTRL)!=14 || write16(LOCK,0xe551)) return -1;
    int rc=-1;
    if (!write16(LOAD+4,30) && !write16(LOAD,0)) {
        for (unsigned i=0;i<10000;i++) {
            int flags=read16(RAW);
            if (flags<0) break;
            if (!(flags&16)) { rc=0; break; }
        }
    }
    return write16(LOCK,0x1aae) ? -1 : rc;
}
#endif
