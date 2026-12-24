#include "user.h"
extern char probes[];
void _start(void)
{
    for (unsigned round=0;round<2;round++) {
        for (unsigned i = 0; i<300; i++) {
            unsigned j=round ? 299-i : i;
            unsigned (*fun)(void)=(unsigned (*)(void))((uintptr_t)(probes+j*4096)|1);
            if (fun()!=(j&255)) sys_exit(41);
            if (*(volatile unsigned char *)(probes+j*4096+2000)!=(j&255)) sys_exit(42);
        }
    }
    sys_exit(0);
}
