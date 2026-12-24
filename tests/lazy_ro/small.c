#include "user.h"
#include "pios/bin.h"
PIOS_PACKAGE_VERSION("1.0.0");
extern char probes[];
void _start(void)
{
    for (unsigned round=0;round<2;round++) {
        for (unsigned i = 0; i<8; i++) {
            unsigned j=round ? 7-i : i;
            unsigned (*fun)(void)=(unsigned (*)(void))((uintptr_t)(probes+j*4096)|1);
            if (fun()!=(j&255)) sys_exit(41);
            if (*(volatile unsigned char *)(probes+j*4096+2000)!=(j&255)) sys_exit(42);
        }
    }
    int child=(int)svc3(SYS_FORK,0,0,0);
    if (child<0)sys_exit(56);
    if (!child) {
        unsigned(*f)(void)=(unsigned(*)(void))((uintptr_t)(probes+7*4096)|1);
        sys_exit(f()==7 ? 0 : 57);
    }
    int status=1;
    if(sys_wait(child,&status)!=child||status)sys_exit(58);
    sys_exit(0);
}
