#include <assert.h>
#include "../drivers/media/vita_sensor.h"
struct trace { unsigned n,addr; int values[8]; };
static int transfer(void *ctx,uint8_t addr,uint8_t reg,uint8_t *value)
{
    struct trace *t=ctx;
    assert(addr==t->addr && t->n<8);
    assert(reg==(addr==0x43?2:t->n?0xf1:0xf0));
    int v=t->values[t->n++];
    if(v<0) return v;
    *value=v;
    return 0;
}
int main(void)
{
    struct trace sp={0,0x43,{0,0,0,0x9c,0,0,0,0x9c}};
    struct trace gc={0,0x40,{0x61,0x53}};
    struct trace bad={0,0x40,{0x61,0,0,0,0,0x53}};
    struct trace nack={0,0x43,{0x9c,-6}};
    assert(vita_sensor_match(SP0821,transfer,&sp)==1 && sp.n==8);
    assert(vita_sensor_match(GC6153,transfer,&gc)==1 && gc.n==2);
    assert(vita_sensor_match(GC6153,transfer,&bad)==0 && bad.n==5);
    assert(vita_sensor_match(SP0821,transfer,&nack)==-6);
}
