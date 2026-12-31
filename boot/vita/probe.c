/* Read-only except for separately built SR or sector trials. */
#include <stdio.h>
#include <string.h>
#include "common.h"
#include "syscode.h"
#include "board.h"
#include "sfc.h"
#include "sfc_poll.h"

static int query(unsigned op, unsigned addr, unsigned *out, unsigned split)
{
    if(op!=5 && op!=0x9f && op!=0x5a && op!=3 && op!=11 && op!=0x35) return -1;
    sfc_base_t *s=SFC_BASE;
    struct sfc_saved saved;
    sfc_poll_begin(&saved);
    s->cmd[0]=op;
    s->cmd[7]=0;
    s->type_info[0]=SFC_TYPEINFO(1,1,WRITE,0);
    if(op==3 || (split && (op==11 || op==0x5a))){
        s->cmd[1]=addr;
        s->type_info[0]|=SFC_TYPEINFO(1,3,WRITE,1)<<8;
        if(op!=3){
            s->cmd[2]=0;
            s->type_info[0]|=SFC_TYPEINFO(1,1,WRITE,0)<<16;
        }
    } else if(op==0x5a || op==11){
        s->cmd[1]=addr<<8;
        s->type_info[0]|=SFC_TYPEINFO(1,4,WRITE,1)<<8;
    }
    unsigned len=(op==5 || op==0x35)?1:op==0x9f?3:4;
    s->type_info[1]=(uint32_t)SFC_TYPEINFO(1,len,READ,0)<<24;
    s->type_info[2]=0;
    s->int_clr=1;
    s->soft_req|=1;
    unsigned timeout=100000;
    while(!(s->status&1)&&--timeout){}
    if(timeout) *out=s->cmd[7];
    sfc_poll_end(&saved);
    return timeout?0:-1;
}
static void inspect(void)
{
    unsigned id=0,sr=0,again=0,raw=0;
    if(query(5,0,&sr,0)||query(0x9f,0,&id,0)||query(0x9f,0,&again,0)){
        puts("PROBE SFC timeout");
        return;
    }
    printf("PROBE JEDEC=%06x repeat=%06x SR1=%02x\n",id>>8,again>>8,sr>>24);
    fflush(stdout);
    if(query(0x35,0,&raw,0)) return;
    printf("PROBE SR2=%02x\n",raw>>24);
    for(unsigned addr=0;addr<=36;addr+=36){
        unsigned slow,fast,separate;
        if(query(3,addr,&slow,0) || query(11,addr,&fast,0) ||
           query(11,addr,&separate,1)) return;
        printf("PROBE addr=%x mapped=%08x slow=%08x fast=%08x split=%08x\n",
               addr,REG32(NOR_MAP+addr),__builtin_bswap32(slow),
               __builtin_bswap32(fast),__builtin_bswap32(separate));
    }
    unsigned alt;
    if(query(0x5a,0,&raw,0) || query(0x5a,0,&alt,1)) return;
    printf("PROBE SFDP packed=%08x split=%08x\n",raw,alt);
    unsigned split=raw!=0x53464450;
    if(split && alt!=0x53464450) return;
    unsigned ptr=0;
    for(unsigned i=0;i<16;i+=4){
        if(query(0x5a,i,&raw,split)) return;
        printf("PROBE SFDP %02x=%08x\n",i,__builtin_bswap32(raw));
        if(i==12) ptr=__builtin_bswap32(raw)&0xffffff;
    }
    if(ptr<16 || ptr>0xffffbf) return;
    for(unsigned i=0;i<16;i++){
        if(query(0x5a,ptr+4*i,&raw,split)) return;
        printf("PROBE BFPT %02u=%08x\n",i+1,__builtin_bswap32(raw));
    }
}

void vita_probe(void)
{
    printf("PROBE chip=%08x map=%08x smc_id=%08x ahb=%08x\n",
        sys_data.chip_id,REG32(0x205000e0),REG32(0x20500168),REG32(0x205000b4));
    if(sys_data.chip_id!=0x65620001) return;
    static const unsigned regs[]={0,4,16,0x50,0x54,0x58,0x5c,0x80,0x84,0x94};
    for(unsigned i=0;i<sizeof regs/sizeof *regs;i++)
        printf("PROBE SMC %02x=%08x\n",regs[i],REG32(0x20000000+regs[i]));
    printf("PROBE CLK=%08x SFC=%08x timing=%08x sample=%08x\n",
        REG32(0x8b00004c),SFC_BASE->cmd_set,SFC_BASE->timing,SFC_BASE->rd_sample);
    printf("PROBE reset=%08x vector=%08x\n",REG32(NOR_MAP),REG32(NOR_MAP+36));
    fflush(stdout);
    printf("PROBE SFC_IEN=%08x status=%08x\n",SFC_IEN,SFC_BASE->status);
    inspect();
    puts("PROBE read complete");
#ifdef PIOS_SECTOR_TRIAL
    extern int sector_masked(uint8_t *);
    uint8_t hashes[64]={0};
    puts("PROBE scratch 393000");
    fflush(stdout);
    int rc=sector_masked(hashes);
    printf("PROBE scratch rc=%d\n",rc);
    for(unsigned i=0;i<64;i++){
        if(!(i%32)) printf("PROBE %s ",i?"after":"before");
        printf("%02x",hashes[i]);
        if(i%32==31) puts("");
    }
    fflush(stdout);
    if(rc<=-4 && rc>=-8) for(;;){}
#endif
#ifdef PIOS_SR_TRIAL
    extern int sr_trial(int (*)(unsigned,unsigned,unsigned *,unsigned),unsigned *);
    unsigned values[3];
    fflush(stdout);
    int rc=sr_trial(query,values);
    printf("PROBE SR before=%04x temporary=%04x final=%04x rc=%d\n",
           values[0],values[1],values[2],rc);
    if(rc==-2){
        puts("PROBE restore unconfirmed; power cycle required");
        fflush(stdout);
        for(;;){}
    }
#endif
    fflush(stdout);
}

#ifndef PIOS_NOR_DIAGNOSTIC
#include "drivers/power/power.h"
#include "drivers/power/battery_internal.h"
int main(int argc,char **argv)
{
    vita_probe();
    if(argc==1 && !strcmp(argv[0],"wdg60")){
        puts("PROBE starting watchdog");
        fflush(stdout);
        if(boot_watchdog(1)) puts("PROBE watchdog failed");
        else {
            unsigned start=sys_timer_ms();
            printf("PROBE watchdog armed ctrl=%04x\n",adi_read(0x82001048));
            fflush(stdout);
            for(unsigned i=1;i<=13;i++){
                sys_wait_ms(5000);
                printf("PROBE elapsed=%u high=%04x low=%04x\n",
                       sys_timer_ms()-start,adi_read(0x8200105c),adi_read(0x82001058));
                fflush(stdout);
            }
            puts("PROBE no reset after 65s");
        }
        fflush(stdout);
    }
    else {
        unsigned absent=0;
        do {
            sys_wait_ms(10);
        } while(!vita_unplugged(&absent,adi_read(0x82001000u+BAT_STATUS)));
        power_off();
    }
    for(;;){}
}

void lcd_appinit(void)
{
    sys_data.display.w2=sys_data.display.w1;
    sys_data.display.h2=sys_data.display.h1;
}

/* No keypad consumers in this RAM-only diagnostic. */
void keytrn_init(void) {}
#endif
