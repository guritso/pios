/* BNEP PANU control policy. BTstack remains the only L2CAP/HCI owner.
 * A new outgoing setup is also the barrier between network lifetimes. */
#include <stdint.h>
#include <string.h>
#include "lane.h"

extern unsigned char data_start[], data_end[], bss_start[], bss_end[];
static unsigned char initial[64] __attribute__((section(".snapshot")));
static unsigned saved __attribute__((section(".snapshot")));
static unsigned link_id, phase;

static void reset_network(void)
{
    unsigned n=(uintptr_t)data_end-(uintptr_t)data_start;
    if (!saved) {
        memcpy(initial,data_start,n);
        saved=1;
    }
    memcpy(data_start,initial,n);
    memset(bss_start,0,(uintptr_t)bss_end-(uintptr_t)bss_start);
    memset((void *)0x10048000,0,0x500);
}

static unsigned be16(const unsigned char *p) { return p[0]*256u+p[1]; }

/* Return: action in low byte, status code in next 16 bits.
 * 0 ignore, 1 transmit, 2 opened, 3 refused, 4 close, 5/6 install filters. */
unsigned control(volatile struct lane *m)
{
    unsigned words[36]={0}, n=m->size, kind=m->pad[1], id=m->epoch;
    unsigned char *p=(void *)words;
    if (!id || n>144) return 0;
    for (unsigned i=0;i<(n+3)/4;i++) words[i]=i<14 ? m->data[i] : m->tail[i-14];
    unsigned action=1, tx=0;
    if (kind==5 && n==4) {
        if (id!=link_id) {
            reset_network();
            link_id=id;
        }
        phase=1;
        for (int i=3;i>=0;i--) p[i+3]=p[i];
        p[0]=1; p[1]=1; p[2]=2;
        tx=7;
    } else if (id==link_id && phase && n) {
        unsigned cmd=p[0], code=0;
        if (kind==7 && (cmd==1 || cmd==2)) return 0;
        switch (cmd) {
        case 0:
            if (n!=2) return 0;
            phase=0;
            return 4;
        case 1: {
            if (n<2) goto unknown;
            unsigned w=p[1];
            if (w!=2 && w!=4 && w!=16) code=3;
            else if (n!=2+2*w) goto unknown;
            else {
                static const unsigned char suffix[]={0,0,16,0,128,0,0,128,95,155,52,251};
                for (unsigned i=0;i<2;i++) {
                    unsigned char *a=p+2+i*w;
                    if ((w>2 && be16(a)) || (w==16 && memcmp(a+4,suffix,12)) ||
                        be16(a+(w==2?0:2))!=(i?0x1116:0x1115)) { code=i+1; break; }
                }
                if (phase!=2) code=4;
            }
            break;
        }
        case 2:
            if (phase!=1 || n!=3) return 0;
            code=be16(p+1);
            phase=code?0:2;
            return code?(3|(code<<8)):2;
        case 3: case 5: {
            if (phase!=2 || n<3) goto unknown;
            unsigned len=be16(p+1), w=cmd==3?2:6;
            if (len>16*w) code=3;
            else if (n!=len+3 || len%(2*w)) code=2;
            else for (unsigned i=3;i<n;i+=2*w)
                if (memcmp(p+i,p+i+w,w)>0) { code=2; break; }
            if (!code) action=cmd==3?5:6;
            break;
        }
        case 4: case 6:
            if (n==3) return 0;
            goto unknown;
        default:
unknown:
            p[0]=1; p[1]=0; p[2]=cmd; tx=3;
            break;
        }
        if (!tx) { p[0]=1; p[1]=cmd+1; p[2]=0; p[3]=code; tx=4; }
    } else return 0;
    m->data[0]=words[0];
    m->data[1]=words[1];
    return action|(tx<<8);
}
