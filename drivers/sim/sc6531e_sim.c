#define PIOS_SIM_DRIVER
#include "pios/sim.h"
#include "pios.h"
#include "sim_engine.h"

/* Posted analogue-die accesses; each operation checks its reply address and
 * has a fixed iteration bound. The engine never waits for a FIFO in a loop. */
#define REG(a) (*(volatile uint32_t *)(uintptr_t)(a))
static uint32_t read32(void *ctx,uint32_t a){(void)ctx;return REG(a);}
static void write32(void *ctx,uint32_t a,uint32_t v){(void)ctx;REG(a)=v;}
static int read_adi(void *ctx,uint32_t addr,uint32_t *v)
{
    (void)ctx;
    unsigned reg=addr-0x82001000u,n=0;
    while(n<256&&!(REG(0x82000004u)&(1u<<21)))n++;
    if(n==256)return 0;
    REG(0x82000008u)=reg;
    for(n=0;n<256;n++){
        uint32_t r=REG(0x8200000cu);
        if(!(r>>31)&&(r>>16)==reg){*v=r&0xffffu;return 1;}
    }
    return 0;
}
static int write_adi(void *ctx,uint32_t addr,uint32_t v)
{
    (void)ctx;
    if(addr!=0x82001444u&&addr!=0x82001448u)return 0;
    unsigned n=0;
    while(n<256&&(REG(0x82000004u)&(1u<<22)))n++;
    if(n==256)return 0;
    REG(addr)=v;
    for(n=0;n<256;n++)if(REG(0x82000004u)&(1u<<21))return 1;
    return 0;
}
static const struct sim_io io={read32,write32,read_adi,write_adi,0};
void sim_start(void)
{
    if(platform!=VITA_BOARD){sim_engine_unsupported();return;}
    sim_engine_begin(&io,uptime_ms);
}
void sim_poll(void)
{
    if(platform==VITA_BOARD)sim_engine_tick(&io,uptime_ms);
}
void sim_status_read(struct pios_sim_status *out)
{
    if(platform!=VITA_BOARD)sim_engine_unsupported();
    sim_engine_read(out);
}
