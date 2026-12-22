/* SC6531E RTC. Register offsets are ADI addresses within 0x82001000.
 * See Documentation/rtc.md for the register and stock calendar evidence. */
#include <stdint.h>
#include "pios.h"
#include "pios/proc.h"
#include "rtc.h"

#define MMIO(a) (*(volatile uint32_t *)(uintptr_t)(a))
enum {
    SEC=0x180, MINUTE=0x184, HOUR=0x188, DAY=0x18c,
    SEC_UPD=0x190, MIN_UPD=0x194, HOUR_UPD=0x198, DAY_UPD=0x19c,
    RAW=0x1b4, CLEAR=0x1b8, COUNTER_ACK=0xf00,
    MODULE_ENABLE=0x408, RTC_CLOCK_ENABLE=0x410,
    MAX_DAY=43829, /* 2099-12-31 minus 1980-01-01 */
    SET_TIMEOUT_MS=1000
};

static int fifo(unsigned bit, unsigned wanted)
{
    for (unsigned i=0; i<256; ++i)
        if ((MMIO(0x82000004) & bit) == wanted) return 1;
    return 0;
}

static int read_reg(unsigned reg, unsigned *out)
{
    if (!fifo(1u<<21,1u<<21)) return -ETIMEDOUT_;
    MMIO(0x82000008)=reg;
    for (unsigned i=0; i<256; ++i) {
        unsigned reply=MMIO(0x8200000c);
        if (reply>>31) continue;
        if ((reply>>16)!=reg) return -EIO_;
        *out=reply&0xffffu;
        return 0;
    }
    return -ETIMEDOUT_;
}

/* No call path can write the alarm, enables, calibration, power or scratch. */
static int write_reg(unsigned reg, unsigned value)
{
    if (reg!=SEC_UPD && reg!=MIN_UPD && reg!=HOUR_UPD && reg!=DAY_UPD &&
        !(reg==CLEAR && value==COUNTER_ACK)) return -EINVAL_;
    if (!fifo(1u<<22,0)) return -ETIMEDOUT_;
    MMIO(0x82001000u+reg)=value;
    return fifo(1u<<21,1u<<21) ? 0 : -ETIMEDOUT_;
}

static int gates(void)
{
    unsigned a,b;
    if (platform!=VITA_BOARD) return -ENODEV_;
    int rc=read_reg(MODULE_ENABLE,&a);
    if (!rc) rc=read_reg(RTC_CLOCK_ENABLE,&b);
    return rc ? rc : (a & b & 2) ? 0 : -ENODEV_;
}

static int sample(uint32_t *seconds)
{
    unsigned s,m,h,d;
    int rc=read_reg(SEC,&s);
    if (!rc) rc=read_reg(MINUTE,&m);
    if (!rc) rc=read_reg(HOUR,&h);
    if (!rc) rc=read_reg(DAY,&d);
    if (rc) return rc;
    s&=63; m&=63; h&=31;
    if (s>=60 || m>=60 || h>=24 || d>MAX_DAY) return -ENODATA_;
    *seconds=((d*24+h)*60+m)*60+s;
    return 0;
}

static int stable(uint32_t *result)
{
    uint32_t prev,cur;
    int rc=sample(&prev);
    if (rc) return rc;
    for (unsigned i=0; i<3; ++i) {
        if ((rc=sample(&cur))) return rc;
        if (cur==prev) { *result=cur; return 0; }
        prev=cur;
    }
    return -EAGAIN_; /* Never mix the date before midnight with the time after. */
}

static unsigned leap(unsigned y) { return !(y%4) && (y%100 || !(y%400)); }
static unsigned monthlen(unsigned y,unsigned m)
{
    static const uint8_t lens[]={31,28,31,30,31,30,31,31,30,31,30,31};
    return lens[m-1]+(m==2 && leap(y));
}

static int encode(const struct pios_calendar *c,uint32_t *v)
{
    unsigned days=0;
    if (c->year<1980 || c->year>2099 || !c->month || c->month>12 ||
        !c->day || c->day>monthlen(c->year,c->month) || c->hour>23 ||
        c->minute>59 || c->second>59 || c->reserved) return -EINVAL_;
    for (unsigned i=1980; i<c->year; ++i) days+=365+leap(i);
    for (unsigned i=1; i<c->month; ++i) days+=monthlen(c->year,i);
    *v=(((days+c->day-1)*24+c->hour)*60+c->minute)*60+c->second;
    return 0;
}

static void decode(uint32_t v, struct pios_calendar *c)
{
    unsigned d=v/86400,y=1980,m=1;
    while (d>=365+leap(y)) { d-=365+leap(y); ++y; }
    while (d>=monthlen(y,m)) { d-=monthlen(y,m); ++m; }
    c->year=y; c->month=m; c->day=d+1; c->reserved=0;
    c->hour=v/3600%24; c->minute=v/60%60; c->second=v%60;
}

static unsigned gen,start_ms,pending;
static uint32_t target;
static int last;

static int step_set(void)
{
    unsigned bits, age=(uint32_t)(uptime_ms-start_ms);
    uint32_t now;
    if (!pending) return last;
    int rc=read_reg(RAW,&bits);
    if (!rc && (bits&COUNTER_ACK)!=COUNTER_ACK)
        rc=age<SET_TIMEOUT_MS ? -EAGAIN_ : -ETIMEDOUT_;
    if (!rc) {
        rc=stable(&now);
        if (!rc && (now<target || now-target>age/1000+1)) rc=-EIO_;
        /* Clear only the four counter update ACKs; unrelated IRQs stay pending. */
        if (!rc) rc=write_reg(CLEAR,COUNTER_ACK);
    }
    if (rc==-EAGAIN_ && age<SET_TIMEOUT_MS) return rc;
    pending=0;
    last=rc==-EAGAIN_ ? -ETIMEDOUT_ : rc;
    return last;
}

int rtc_read_calendar(struct pios_calendar *out)
{
    uint32_t now;
    int rc=gates();
    if (!rc && pending) rc=step_set();
    if (!rc) rc=stable(&now);
    if (!rc) decode(now,out);
    return rc;
}

int rtc_begin_set(const struct pios_calendar *c)
{
    uint32_t value;
    unsigned bits;
    int rc=encode(c,&value);
    if (!rc) rc=gates();
    if (rc) return rc;
    if (pending && step_set()==-EAGAIN_) return -EBUSY_;
    /* Stale flags must go away before they can acknowledge this request. */
    rc=write_reg(CLEAR,COUNTER_ACK);
    if (!rc) rc=read_reg(RAW,&bits);
    if (!rc && (bits&COUNTER_ACK)) rc=-EBUSY_;
    if (!rc) rc=write_reg(SEC_UPD,c->second);
    if (!rc) rc=write_reg(MIN_UPD,c->minute);
    if (!rc) rc=write_reg(HOUR_UPD,c->hour);
    if (!rc) rc=write_reg(DAY_UPD,value/86400);
    if (rc) return rc; /* A failed ADI transaction may already have landed. */
    gen=gen==0x7fffffff ? 1 : gen+1;
    pending=1; start_ms=uptime_ms; target=value;
    return (int)gen;
}

int rtc_poll_set(unsigned ticket)
{
    return !ticket || ticket!=gen ? -EINVAL_ : step_set();
}
