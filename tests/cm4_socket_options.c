/* Host test of the real client() implementation and actual lwIP TCP PCB
 * flag macros (same lwIP profile/source as the Cortex-M4 image). No network. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "lwip/init.h"
#include "lwip/tcp.h"
#include "lwip/udp.h"
#include "lwip/dns.h"
#include "lwip/timeouts.h"
uint32_t sys_now(void) {return 0;}
uint32_t pan_random(void) {return 1234567;}
#include "client.h"
static unsigned request(unsigned op,unsigned id,unsigned option,unsigned value,unsigned *actual){
    unsigned words[36]={op,id,option,value};
    client(words);
    *actual=words[2];return words[0];
}
int main(void){
    lwip_init();
    unsigned actual=~0u;
    clients[0].tcp=tcp_new();assert(clients[0].tcp);
    clients[0].state=2;
    assert(!tcp_nagle_disabled(clients[0].tcp));
    assert(request(9,0,0,0,&actual)==2&&actual==1);
    assert(request(8,0,0,0,&actual)==2&&actual==0);
    assert(tcp_nagle_disabled(clients[0].tcp));
    assert(request(9,0,0,0,&actual)==2&&actual==0);
    assert(request(8,0,0,2,&actual)==4&&tcp_nagle_disabled(clients[0].tcp));
    assert(request(8,0,1,1,&actual)==4&&tcp_nagle_disabled(clients[0].tcp));
    assert(request(8,0,0,1,&actual)==2&&actual==1);
    assert(!tcp_nagle_disabled(clients[0].tcp));
    assert(request(9,0,0,0,&actual)==2&&actual==1);
    clients[1].udp=udp_new();assert(clients[1].udp);clients[1].state=2;
    assert(request(8,1,0,0,&actual)==4);
    assert(request(9,2,0,0,&actual)==4);
    clients[0].state=3;
    assert(request(8,0,0,0,&actual)==4&&!tcp_nagle_disabled(clients[0].tcp));
    tcp_abort(clients[0].tcp);udp_remove(clients[1].udp);
    puts("Real lwIP worker PCB option set/get, invalid and non-TCP rejection: PASS");
    return 0;
}
