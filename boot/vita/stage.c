#include "board.h"
#include "splash.h"
static const uint8_t public_key[32]={
#include "ab_public.inc"
};
extern void jump_kernel(void) __attribute__((noreturn));
static const struct ab_device device={
    {(void *)SLOT_ADDR(0),(void *)SLOT_ADDR(1)},public_key,SLOT_SIZE,nor_erase,nor_program
};
static int protected_erase(unsigned bank)
{
    int good=ab_choose(device.slot[0],device.slot[1],SLOT_SIZE,public_key,1);
    return good<0 || bank!=(unsigned)(1-good) ? -1 : nor_erase(bank);
}
/* Callable only by a RAM-resident recovery transport before kernel entry. */
int vita_install(ab_read_at read,const void *handle,uint32_t size)
{
    if(nor_probe()) return -1;
    struct ab_device safe=device;
    safe.erase=protected_erase;
    return ab_install_stream(&safe,read,handle,size);
}

static uint32_t phase_begin;
static void boot_observe(enum ab_boot_phase phase)
{
    uint32_t ms=vita_boot_ms();
    switch(phase){
    case AB_BOOT_INSPECT: VITA_TIMING->inspect=ms;break;
    case AB_BOOT_AUTH_BEGIN: phase_begin=ms;break;
    case AB_BOOT_AUTH_DONE: VITA_TIMING->auth_ms+=ms-phase_begin;break;
    case AB_BOOT_COPY_BEGIN: phase_begin=VITA_TIMING->copy_begin=ms;++VITA_TIMING->copies;break;
    case AB_BOOT_COPY_DONE: VITA_TIMING->copy_done=ms;VITA_TIMING->copy_ms+=ms-phase_begin;break;
    case AB_BOOT_HASH_BEGIN: phase_begin=ms;break;
    case AB_BOOT_VERIFY_DONE: VITA_TIMING->verify=ms;VITA_TIMING->hash_ms+=ms-phase_begin;break;
    }
}

void stage(void)
{
    uint32_t version;
    int good;
    VITA_TIMING->magic=0;
    VITA_TIMING->version=1;
    VITA_TIMING->copies=0;
    VITA_TIMING->auth_ms=VITA_TIMING->copy_ms=VITA_TIMING->hash_ms=0;
    VITA_TIMING->stage=vita_boot_ms();
    VITA_TIMING->splash_status=vita_early_splash();
    VITA_TIMING->splash=vita_boot_ms();
    /* With an unsupported NOR profile a confirmed bank remains bootable.
     * nor_program rejects a trial marker and ab_load falls back. */
    int writable=!nor_probe();
    VITA_TIMING->probe=vita_boot_ms();
    int selected=ab_load_boot_observed(&device,(void *)KERNEL_BASE,SLOT_SIZE,&version,&good,boot_observe);
    if(selected<0) vita_boot_failure(VITA_NO_BANK);
    int trial=selected!=good;
    if(trial && (!writable || boot_watchdog(1))){
        if(boot_watchdog(0)) vita_boot_failure(VITA_WATCHDOG);
        int fallback;
        selected=ab_load_boot_observed(&device,(void *)KERNEL_BASE,SLOT_SIZE,&version,&fallback,boot_observe);
        if(selected!=good) vita_boot_failure(VITA_ROLLBACK);
        trial=0;
    }
    REG32(0x143b0000)=BOOT_MAGIC | selected | (trial<<1);
    REG32(0x143b0004)=version;
    for(unsigned i=0;i<32;i++) ((volatile uint8_t *)0x143b0008)[i]=public_key[i];
    VITA_TIMING->slot=(unsigned)selected;
    VITA_TIMING->release=version;
    VITA_TIMING->handoff=vita_boot_ms();
    VITA_TIMING->magic=VITA_TIMING_MAGIC;
    jump_kernel();
}
