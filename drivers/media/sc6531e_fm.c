#include "sc6531e_fm.h"
#ifndef FM_TEST
#include "common.h"
#include "syscode.h"
#define MMIO(a) (*(volatile uint32_t *)(uintptr_t)(a))
#endif
#define FM(off) MMIO(0x88002000u+(off))
#define SERIAL MMIO(0x8d000000u)
#define RESET MMIO(0x8b000068u)
#define RUN (1u<<31)
#define FREEZE (1u<<22)

/* SC6531E ch. 8. VITA receiver defaults at 042b3234 in the stock RAM image.
 * Offsets in words. No executable firmware or arbitrary address writes. */
static const struct { uint8_t index; uint32_t value; } defaults[] = {
    { 0,0x02001011u},    { 1,0x000112eeu},    { 3,0x08017ed0u},
    { 4,0x00000000u},    { 5,0x00000014u},    { 6,0x00000000u},
    { 7,0x000155ccu},    { 8,0x6401a5e0u},    { 9,0x001f0023u},
    {10,0x00dc7fffu},    {15,0x00007fffu},    {16,0x00000bb8u},
    {17,0x006f0800u},    {18,0x1f050bb8u},    {19,0x00f60c12u},
    {20,0x00020607u},    {21,0x00f600d8u},    {22,0x0cd80000u},
    {23,0x000001a6u},    {39,0x019c0197u},    {24,0x0d040120u},
    {25,0x00fe00eeu},    {26,0xfdf70009u},    {27,0xfef80003u},
    {28,0x00000190u},    {29,0x00640064u},    {30,0x200501bau},
    {31,0x00000002u},    {32,0x00000005u},    {33,0x00070100u},
    {34,0x01a601a1u},    {35,0x0b0a3356u},    {36,0x01ad01a1u},
    {37,0x01a901a5u},    {38,0x00000202u},    {40,0x0011f400u},
    {64,0x084ecb20u},    {65,0x06dc063cu},    {69,0x00100190u},
    {72,0x007be76cu},    {73,0x002e35a0u},    {74,0x03000540u},
    {79,0x00220020u},    {80,0x00290021u},    {81,0xd000002cu},
    {88,0x00000018u},    { 2,0x00000028u},
};
static const struct { uint32_t addr,mask; } clocks[] = {
    {0x20500040,1u<<18},{0x8b0000a8,0x20000c00},{0x8b0000ac,0x200200},
    {0x8b0002c8,0x404},{0x8b0002e4,0x200000}
};
#define COUNT(a) (sizeof(a)/sizeof((a)[0]))
static uint32_t saved[COUNT(clocks)];
static int active,pending,direction;
static unsigned khz,started;

static unsigned rf_read(unsigned reg)
{
    SERIAL=RUN|(reg<<16);
    sys_wait_ms(1);
    return SERIAL&65535;
}
static void rf_write(unsigned reg,unsigned value)
{
    SERIAL=(reg<<16)|value;
    sys_wait_ms(1);
}
static void stop_tune(void)
{
    FM(4)&=~RUN;
    FM(0x30)=0;
    FM(0x34)=1;
    FM(0)&=~FREEZE;
}
static void restore_clocks(void)
{
    for(unsigned i=COUNT(clocks);i--;){
        uint32_t a=clocks[i].addr;
        MMIO(a)=(MMIO(a)&~clocks[i].mask)|saved[i];
    }
}
void fm_survey_close(void)
{
    if(!active) return;
    stop_tune();
    rf_write(68,rf_read(68)&0xfff);
    restore_clocks();
    active=pending=0;
}
static const uint8_t step[]={0,0,0,1,1,2,2,3,3,4,4,4};
static int ready(unsigned offset,unsigned mask,unsigned limit)
{
    unsigned start=sys_timer_ms();
    do {
        if(FM(offset)&mask) return 1;
        sys_wait_ms(1);
    } while(sys_timer_ms()-start<limit);
    return 0;
}

static void change(unsigned addr,unsigned mask,unsigned value)
{
    rf_write(addr,(rf_read(addr)&~mask)|value);
}

static int rc_count(unsigned code,int reference)
{
    FM(0x130)=(FM(0x130)&~0xff00u)|(reference?0x6400:0);
    change(30,0xfc,code<<2);
    FM(0x130)|=17;
    change(108,0,0x8000);
    FM(0x134)|=1;
    sys_wait_ms(1);
    FM(0x134)|=0x30;
    int count=-1;
    if(ready(0xe0,1u<<28,50)) count=FM(0xd0)&255;
    FM(0x130)&=~1u;
    FM(0x134)&=~0x10u;
    FM(0x134)&=~0x20u;
    FM(0x134)&=~1u;
    change(108,0x8000,0);
    return count;
}

/* Characterize the entire six-bit control range in the isolated survey.
 * Prefer a central code when several steps give the same counter value. */
static int trim_rc(struct fm_cal *cal)
{
    change(68,0xf000,0x6000);
    cal->reference=rc_count(32,1);
    if(cal->reference<8 || cal->reference==255) return -1;
    int best=32,error=256;
    for(unsigned i=0;i<64;i++){
        unsigned code=(32+i)&63;
        int v=rc_count(code,0);
        if(v<0) return -1;
        cal->curve[code]=v;
        int delta=v-(cal->reference-8);
        int distance=delta<0?-delta:delta;
        if(distance<error){ best=code; error=distance; }
    }
    cal->final=rc_count(best,0);
    return cal->final<0?-1:best;
}

static int dc_read(unsigned shift,unsigned code)
{
    change(16,127u<<shift,code<<shift);
    FM(0x134)|=1;
    FM(0x134)|=256;
    int value=-4096;
    if(ready(0xe0,1u<<24,50)){
        unsigned raw=(FM(0xe0)>>(shift==9?0:12))&4095;
        value=raw>=2048?(int)raw-4096:(int)raw;
    }
    FM(0x134)&=~257u;
    return value;
}
static int trim_dc(unsigned shift)
{
    int initial=dc_read(shift,0);
    if(initial==-4096) return -1;
    unsigned sign=initial<0?64:0,best=0;
    int error=initial<0?-initial:initial;
    int lo=1,hi=63;
    while(error && lo<=hi){
        int mid=(lo+hi)/2;
        int value=dc_read(shift,sign|mid);
        if(value==-4096) return -1;
        int distance=value<0?-value:value;
        if(distance<error){ best=sign|mid; error=distance; }
        if((value<0)==(initial<0)) lo=mid+1;
        else hi=mid-1;
    }
    return best;
}

static int offsets(uint16_t *dc)
{
    static const uint8_t gains[]={0,4,6,8,10};
    change(10,0,0x6000);
    change(108,0,0x6000);
    rf_write(32,0x6e00);
    rf_write(33,0xf000);
    rf_write(34,0x24b5);
    rf_write(35,0x9000);
    change(41,0,0x8000);
    change(51,0x2000,0xc000);
    change(68,0xf000,0x7000);
    for(unsigned i=0;i<COUNT(gains);i++){
        change(31,0x1e00,gains[i]<<9);
        change(16,0xfffc,0);
        int x=trim_dc(9);
        if(x<0) return -1;
        change(16,0xfffc,0);
        int y=trim_dc(2);
        if(y<0) return -1;
        dc[i]=(x<<7)|y;
    }
    return 0;
}

/* Bounded Q13 ratio without a 64-bit divide routine in the RAM loader. */
static int ratio(int64_t n,int64_t d)
{
    int neg=n<0;
    if(neg) n=-n;
    if(n>=2*d) return 16384;
    unsigned v=0;
    for(unsigned i=0;i<14;i++){
        v*=2;
        if(n>=d){ n-=d; v++; }
        n*=2;
    }
    int rounded=(int)v+(n>=d);
    return neg?-rounded:rounded;
}
static unsigned iq_word(unsigned x,unsigned y)
{
    int64_t a=(int16_t)x,b=(int16_t)(x>>16);
    int64_t c=(int16_t)y,d=(int16_t)(y>>16);
    /* Invert the I/Q correlation matrix directly. The determinant is
     * the difference of the desired and image powers. */
    int64_t det=a*a+b*b-c*c-d*d;
    if(det<0) det=-det;
    if(!det) return 0;
    int gain=ratio((a+c)*(a+c)+(b-d)*(b-d),det);
    int phase=ratio(-2*(a*d+b*c),det);
    if(gain<6144 || gain>10240 || phase>2048 || phase< -2048) return 0;
    return ((unsigned)gain<<15)|((unsigned)phase&32767);
}
static void profile(void)
{
    for(unsigned i=0;i<COUNT(defaults);i++)
        FM(4*defaults[i].index)=defaults[i].value;
    FM(0x170)=0x300180;
}
static unsigned trim_iq(void)
{
    profile();
    change(41,0,0x8000);
    change(68,0xf000,0x8000);
    stop_tune();
    FM(12)=0x06414500;
    FM(0x120)=0x7ccccc;
    FM(0x18)=2;
    FM(0x30)=1;
    FM(4)|=RUN;
    unsigned result=0;
    if(ready(0x38,1,1000)){
        FM(4)&=~8u;
        rf_write(31,0xf000);
        FM(0x12c)=0;
        sys_wait_ms(1);
        FM(0x12c)=RUN;
        if(ready(0xcc,1u<<16,200))
            result=iq_word(FM(0xd8),FM(0xdc));
        FM(0x12c)=0;
    }
    stop_tune();
    return result;
}
static int calibrate(struct fm_cal *cal)
{
    static const uint8_t regs[]={9,10,16,30,31,32,33,34,35,41,50,51,68,108};
    unsigned before[COUNT(regs)];
    for(unsigned i=0;i<COUNT(regs);i++) before[i]=rf_read(regs[i]);
    change(9,0,0xe000);
    change(50,0,0xc000);
    change(51,0,0xc000);
    change(108,0,0xa000);
    cal->rc=trim_rc(cal);
    int err=-6;
    if(cal->rc>=0){
        rf_write(108,before[13]);
        err=offsets(cal->dc)?-7:0;
    }
    change(68,0xf000,0x5000);
    for(unsigned i=0;i<COUNT(regs);i++)
        if(regs[i]!=30 || err) rf_write(regs[i],before[i]);
    if(err) return err;
    for(unsigned i=0;i<12;i++) rf_write(17+i,cal->dc[step[i]]<<2);
    cal->iq=trim_iq();
    for(unsigned i=0;i<COUNT(regs);i++)
        if(regs[i]==31 || regs[i]==41 || regs[i]==68) rf_write(regs[i],before[i]);
    return cal->iq?0:-8;
}
int fm_survey_open(struct fm_cal *cal)
{
    static const uint16_t rf[][2]={
        {65,0x8020},{55,0x5540},{56,0x5800},{63,0x7000},
        {64,0x8000},{49,0x1200},{46,0}
    };
    static const uint8_t gain[]={122,120,118,102,86,70,54,38,36,20,4,2,0};
    static const uint8_t threshold[]={136,170,176,182,188,194,200,206,212,218,224,230,236,16};
    if(!cal || active || (RESET&(1u<<23))) return -1;
    for(unsigned i=0;i<COUNT(clocks);i++){
        unsigned a=clocks[i].addr,m=clocks[i].mask;
        saved[i]=MMIO(a)&m;
        MMIO(a)=(MMIO(a)&~m)|(i?m:0);
    }
    sys_wait_ms(1);
    RESET|=1u<<23;
    sys_wait_ms(1);
    RESET&=~(1u<<23);
    sys_wait_ms(1);
    for(unsigned i=0;i<COUNT(rf);i++) rf_write(rf[i][0],rf[i][1]);
    if(rf_read(55)!=0x5540 || rf_read(56)!=0x5800){
        restore_clocks();
        return -2;
    }
    active=1;
    int err=calibrate(cal);
    if(err){ fm_survey_close(); return err; }
    FM(0)|=1u<<13;
    sys_wait_ms(1);
    FM(0)&=~(1u<<13);
    profile();
    FM(0x10)=1;
    for(unsigned i=0;i<COUNT(gain);i++){
        FM(0x400+i*8)=(gain[i]<<8)|(1+6*i);
        FM(0x404+i*8)=(threshold[i+1]<<22)|(threshold[i]<<14)|cal->dc[step[gain[i]&15]];
    }
    FM(0x10)=0;
    FM(0x12c)=0xc0000000u|cal->iq;
    FM(0x170)=0x300180; /* muted, no audio route */
    rf_write(68,(rf_read(68)&4095)|0x5000);
    rf_write(41,rf_read(41)|0x8000);
    return 0;
}
int fm_begin(unsigned freq,int dir)
{
    if(!active || freq<87500 || freq>108000 || freq%100) return -1;
    pending=0;
    khz=freq;
    direction=dir;
    stop_tune();
    if(FM(0x38)&1) return -2;
    int alternate=!direction && (khz==89700 || khz==93000 || khz==102500);
    FM(0x120)=alternate?0x41893:0x7be76c;
    if(direction){
        FM(0x14)=205;
        FM(0x1c)=87500;
        FM(0x20)=(100u<<24)|108000u;
        if(direction>0) FM(0)|=1u<<19;
        else FM(0)&=~(1u<<19);
    } else FM(0)|=FREEZE;
    FM(0x0c)=khz|((alternate?384u:128u)<<20);
    FM(0x18)=direction?1:2;
    FM(0x30)=1;
    FM(4)|=RUN;
    started=sys_timer_ms();
    pending=1;
    return 0;
}
void fm_mute(int mute)
{
    if(!active) return;
    if(mute) FM(0x170)|=1u<<21;
    else FM(0x170)&=~(1u<<21);
}
int fm_result(struct fm_sample *s)
{
    if(!active || !s || !pending) return -1;
    unsigned now=sys_timer_ms();
    if(pending==1){
        if(!(FM(0x38)&1)){
            if(now-started<(direction?20000u:1000u)) return 2;
            stop_tune();
            pending=0;
            return -3;
        }
        FM(0x30)=0;
        FM(0x34)=1;
        FM(0)&=~FREEZE;
        started=now;
        pending=2;
    }
    if(now-started<30) return 2;
    pending=3;
    FM(0)|=FREEZE;
    s->khz=FM(0xb8)&0x1ffff;
    s->rssi_status=FM(0xb0);
    s->input=FM(0xc0)&511;
    s->pilot=FM(0xd4);
    s->offset=FM(0xbc);
    FM(0)&=~FREEZE;
    if(!direction) return s->khz==khz?0:-4;
    if(s->rssi_status&(1u<<16)) return 1; /* completed, no station */
    return s->khz>=87500 && s->khz<=108000 && !(s->khz%100)?0:-4;
}
static int receive(unsigned f,int dir,struct fm_sample *s)
{
    int rc=fm_begin(f,dir);
    if(rc) return rc;
    while((rc=fm_result(s))==2) sys_wait_ms(1);
    return rc;
}
int fm_measure(unsigned khz,struct fm_sample *s)
{
    return receive(khz,0,s);
}
int fm_seek(unsigned khz,int up,struct fm_sample *s)
{
    return receive(khz,up?1:-1,s);
}
