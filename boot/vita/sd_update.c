/* Early boot updater. Never program while Bluetooth or users are running. */
#include "board.h"
#include "pios.h"
#include "pios/storage.h"

#define REQUEST "1:/update.ab"
#define CLAIMED "1:/update.run"

static int read_at(const void *handle, uint32_t offset, uint8_t *dst, uint32_t size)
{
    FIL *file=(FIL *)handle;
    UINT got;
    return f_lseek(file,offset)!=FR_OK || f_tell(file)!=offset ||
           f_read(file,dst,size,&got)!=FR_OK || got!=size;
}

/* The loader supplies its own verification key beside the bank/version.
 * Authenticate the current bank and refuse to replace it even if the
 * other bank acquired a newer confirmation since reset. */
int install_staged(ab_read_at read, const void *handle, uint32_t size)
{
    uint32_t token=REG32(0x143b0000);
    unsigned bank=token&1;
    const struct ab_device d={
        {(void *)SLOT_ADDR(0),(void *)SLOT_ADDR(1)},
        (void *)0x143b0008,SLOT_SIZE,nor_erase,nor_program
    };
    if((token&~1u)!=BOOT_MAGIC || REG32(0x143b0004)!=REG32(SLOT_ADDR(bank)+8) ||
       ab_choose(d.slot[0],d.slot[1],SLOT_SIZE,d.key,1)!=(int)bank)
        return -1;
    if(nor_probe()) return -2;
    return ab_install_stream(&d,read,handle,size);
}

extern int install_masked(ab_read_at,const void *,uint32_t);
void sd_update_boot(void)
{
    static FIL file;
    if((REG32(0x143b0000)&~1u)!=BOOT_MAGIC || sd_health("update")) return;
    /* Claim once. A reset or failed trial cannot trigger a reinstall loop.
     * Keep the claimed file for diagnosis until explicitly removed. */
    FRESULT result=f_rename(REQUEST,CLAIMED);
    if(result==FR_NO_FILE) return;
    if(result!=FR_OK || f_open(&file,CLAIMED,FA_READ)!=FR_OK){
        klog("update","claim","check update.run and SD");
        return;
    }
    int rc=install_masked(read_at,&file,f_size(&file));
    if(f_close(&file)!=FR_OK) klog("update","SD","close failed");
    klog("update","kernel",rc==0?"A pending next boot":rc==1?"B pending next boot":
         rc==-2?"NOR profile or protection":"rejected or I/O error");
}
