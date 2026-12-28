#include "pios/bootctl.h"
#include "board.h"

/* Reserved bottom of the kernel boot stack. Only a pending trial needs
 * the confirmation page. Never expose this operation as a user syscall. */
extern int confirm_masked(unsigned bank);
int confirm_page(unsigned bank)
{
    static const uint8_t zero[AB_PAGE];
    if(bank>1 || nor_probe()) return -1;
    const volatile uint8_t *flash=(void *)SLOT_ADDR(bank);
    for(unsigned i=SLOT_SIZE-AB_TRAILER;i<SLOT_SIZE;i++){
        if(flash[i]!=(i<SLOT_SIZE-AB_PAGE?0:255)) return -1;
    }
    if(nor_program(bank,SLOT_SIZE-AB_PAGE,zero,AB_PAGE)) return -1;
    extern void invalidate_marker(uint32_t);
    invalidate_marker(SLOT_ADDR(bank)+SLOT_SIZE-AB_PAGE);
    for(unsigned i=SLOT_SIZE-AB_PAGE;i<SLOT_SIZE;i++) if(flash[i]) return -1;
    return boot_watchdog(0);
}

int boot_health_ok(void)
{
    unsigned token=REG32(0x143b0000), bank=token&1;
    if((token&~3u)!=BOOT_MAGIC || REG32(0x143b0004)!=REG32(SLOT_ADDR(bank)+8))
        return -1;
    if((token&2) && confirm_masked(bank)) return -1;
    live_init(bank);
    REG32(0x143b0000)=0;
    return 0;
}
