#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#define FM_TEST
static uint32_t fm[512], apb[256], ahb, serial, rf[128], now;
static int no_station, fail, timeout, mismatch, broken;
static uint32_t *mmio(uint32_t a)
{
    assert(!(a&3));
    if(a==0x8d000000) return &serial;
    if(a==0x20500040) return &ahb;
    if(a-0x8b000000<sizeof apb) return &apb[(a-0x8b000000)/4];
    assert(a-0x88002000<sizeof fm);
    return &fm[(a-0x88002000)/4];
}
#define MMIO(a) (*mmio(a))
static unsigned sys_timer_ms(void){return now;}
static void sys_wait_ms(unsigned ms);
#include "../drivers/media/sc6531e_fm.c"
static void sys_wait_ms(unsigned ms)
{
    now+=ms;
    unsigned r=(serial>>16)&32767;
    assert(r<128);
    if(serial&RUN) serial=broken?0:rf[r];
    else if(r) rf[r]=serial&65535;
    FM(0xe0)=0;
    if((FM(0x134)&0x30) && fail!=1){
        FM(0xe0)=1u<<28;
        FM(0xd0)=(FM(0x130)&0xff00)?108:139-((rf[30]>>2)&63);
    }
    if((FM(0x134)&256) && fail!=2){
        int x=(rf[16]>>9)&63,y=(rf[16]>>2)&63;
        FM(0xe0)=(1u<<24)|((12-x)&4095)|(((y-3)&4095)<<12);
    }
    if((FM(0x12c)&RUN) && fail!=3){
        FM(0xcc)=65536;
        FM(0xd8)=8192;
    }
    if(FM(0x34)) FM(0x38)=FM(0x34)=0;
    if((FM(4)&RUN) && FM(0x30) && !timeout){
        FM(0x38)=1;
        FM(0xb8)=(FM(12)&131071)+mismatch;
        FM(0xb0)=0x20042|(no_station<<16);
        if(FM(0x18)==1) FM(0xb8)=91700;
    }
}
int main(void)
{
    struct fm_cal cal={0};
    assert(iq_word(0,0)==0 && iq_word(8192,0)==0x10000000);
    assert(iq_word(8192,8192)==0);
    assert((iq_word(8192,128u<<16)&32767)==32512);
    struct fm_sample s;
    ahb=0xffffffff;
    apb[0xa8/4]=0x400;
    broken=1;
    assert(fm_survey_open(&cal)==-2 && ahb==0xffffffff && apb[0xa8/4]==0x400);
    broken=0;
    for(fail=1;fail<=3;fail++){
        assert(fm_survey_open(&cal)==-5-fail);
        assert(!active && ahb==0xffffffff && !(FM(4)&RUN));
    }
    fail=0;
    assert(!fm_survey_open(&cal));
    assert(cal.rc==39 && cal.iq==0x10000000);
    assert(cal.dc[0]==(12<<7)+67 && (FM(0x404)&16383)==cal.dc[4]);
    assert(fm_measure(87400,&s)<0 && fm_measure(87501,&s)<0 && fm_measure(108100,&s)<0);
    for(unsigned k=87500;k<=108000;k+=100){
        assert(!fm_measure(k,&s));
        assert(s.khz==k && s.rssi_status==0x20042);
    }
    assert(cal.reference==108 && cal.final==100 && cal.curve[63]==76);
    assert(!fm_seek(87500,1,&s) && s.khz==91700 && FM(0x14)==205);
    assert(!fm_begin(87500,1));
    assert(fm_result(&s)==2);
    sys_wait_ms(1);
    assert(fm_result(&s)==2);
    sys_wait_ms(30);
    assert(!fm_result(&s) && s.khz==91700);
    fm_mute(0);
    assert(!(FM(0x170)&(1u<<21)));
    fm_mute(1);
    assert(FM(0x170)&(1u<<21));
    no_station=1;
    assert(fm_seek(108000,0,&s)==1 && !(FM(0)&(1<<19)));
    mismatch=1;
    assert(fm_measure(95000,&s)==-4);
    timeout=1;
    assert(fm_measure(95000,&s)==-3 && !(FM(4)&RUN));
    fm_survey_close();
    assert(ahb==0xffffffff && apb[0xa8/4]==0x400 && !(rf[68]&0xf000));
    assert(fm_measure(95000,&s)<0);
    puts("FM register model: 206 channels, errors and shutdown OK");
}
