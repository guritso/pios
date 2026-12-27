#include "board.h"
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

void stage(void)
{
    uint32_t version;
    int good=ab_choose(device.slot[0],device.slot[1],SLOT_SIZE,public_key,1);
    if(good<0) goto halt;
    /* With an unsupported NOR profile a confirmed bank remains bootable.
     * nor_program rejects a trial marker and ab_load falls back. */
    int writable=!nor_probe();
    int selected=ab_load(&device,(void *)KERNEL_BASE,SLOT_SIZE,&version);
    if(selected<0) goto halt;
    int trial=selected!=good;
    if(trial && (!writable || boot_watchdog(1))){
        if(boot_watchdog(0)) goto halt;
        selected=ab_load(&device,(void *)KERNEL_BASE,SLOT_SIZE,&version);
        if(selected!=good) goto halt;
        trial=0;
    }
    REG32(0x143b0000)=BOOT_MAGIC | selected | (trial<<1);
    REG32(0x143b0004)=version;
    for(unsigned i=0;i<32;i++) ((volatile uint8_t *)0x143b0008)[i]=public_key[i];
    jump_kernel();
halt:
    for(;;) __asm__ volatile("nop");
}
