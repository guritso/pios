#include "vita_sensor.h"

/* VITA stock identify callbacks 0x7e4a8 and 0x7e74a. The SP checks the
 * same register twice. A transfer error never counts as a returned byte. */
int vita_sensor_match(enum vita_sensor sensor,sensor_read read,void *bus)
{
    static const struct { uint8_t addr,reg[2],id[2]; } probes[]={
        [SP0821]={0x43,{2,2},{0x9c,0x9c}},
        [GC6153]={0x40,{0xf0,0xf1},{0x61,0x53}}
    };
    if(!read || (unsigned)sensor>=sizeof probes/sizeof probes[0]) return -1;
    for(unsigned i=0;i<2;i++){
        for(unsigned attempt=0;attempt<4;attempt++){
            uint8_t value;
            int rc=read(bus,probes[sensor].addr,probes[sensor].reg[i],&value);
            if(rc) return rc<0?rc:-1;
            if(value==probes[sensor].id[i]) break;
            if(attempt==3) return 0;
        }
    }
    return 1;
}
