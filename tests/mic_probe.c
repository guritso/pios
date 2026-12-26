/* Opt-in physical level check, not a recorder: no file, replay, network
 * or persistent sample data. Run locally only after explicitly enabling
 * the microphone and telling the device owner. */
#include "user.h"
#include "pios/mic.h"
static void say(const char *s){unsigned n=0;while(s[n])++n;sys_write(1,s,n);}
static void num(unsigned n){
    char b[10];unsigned i=0;
    do{b[i++]='0'+n%10;n/=10;}while(n);
    while(i)sys_write(1,&b[--i],1);
}
static int measure(int fd,const char *name)
{
    int16_t pcm[160];unsigned count=0,peak=0,mean_sum=0,waits=0;
    say(name);
    /* Up to 16,000 samples / 2 s. No unbounded waiting on a fault. */
    while(count<16000u && waits<500u){
        int n=sys_read(fd,pcm,sizeof pcm);
        if(n==-EAGAIN_){++waits;svc3(SYS_SLEEP_MS,10,0,0);continue;}
        if(n<=0 || (n&1)){say(" read error\n");return n?n:-EIO_;}
        unsigned frames=(unsigned)n/2;
        for(unsigned i=0;i<frames;++i){
            int x=pcm[i];unsigned mag=(unsigned)(x<0?-x:x);
            mean_sum+=mag;if(mag>peak)peak=mag;pcm[i]=0;
        }
        count+=frames;
    }
    say(" frames=");num(count);say(" peak=");num(peak);
    say(" mean_abs=");num(count?mean_sum/count:0);say("\n");
    return count>=16000u?0:-ETIMEDOUT_;
}
void _start(void)
{
    struct pios_mic_info state;
    if(svc3(SYS_AUDIO_CONTROL,MICIO_GET,(uintptr_t)&state,sizeof state)<0||state.version!=MIC_INFO_VERSION){
        say("Microphone API unavailable\n");sys_exit(1);
    }
    if(!state.enabled){say("Enable microphone in System first.\n");sys_exit(2);}
    say("Level check only. Stay quiet until the speaking prompt.\n");
    int fd=sys_open(MIC_DEVICE,O_RDONLY);
    if(fd<0){say("Cannot open microphone\n");sys_exit(3);}
    int rc=svc3(SYS_IOCTL,fd,0x4103,8000);
    if(!rc)rc=measure(fd,"Quiet: ");
    if(!rc){say("Speak now for 2 seconds.\n");rc=measure(fd,"Speech: ");}
    sys_close(fd);
    if(!svc3(SYS_AUDIO_CONTROL,MICIO_GET,(uintptr_t)&state,sizeof state)){
        say("Discontinuities=");num(state.overruns);say(" active=");num(state.active);say("\n");
    }
    sys_exit(rc?4:0);
}
