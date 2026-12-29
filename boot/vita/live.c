/* Cooperative NOR update. Only the final commit page makes a slot bootable. */
#include "board.h"
#include "pios/release.h"
#include "crypto/monocypher.h"
#include "pios.h"
#include "pios/bin.h"
#include "pios/battery.h"
#include "pios/bootctl.h"
#include "pios/proc.h"
#include "pios/storage.h"
#include <string.h>

extern int flash_masked(unsigned,unsigned,const uint8_t *,unsigned);
enum { END = SLOT_SIZE-AB_TRAILER, SECTOR = 4096 };
static struct boot_status status;
static FIL file;
static struct bin_image *source;
static unsigned target, pos, size, release, checking_active;
static uint8_t key[32], expected[32], header[AB_HEADER], page[AB_PAGE];
static crypto_blake2b_ctx payload, package;

static const uint8_t *base(unsigned b) { return (const uint8_t *)(uintptr_t)SLOT_ADDR(b); }
static unsigned word(const uint8_t *p)
{
    unsigned n;
    memcpy(&n,p,4);
    return n;
}
static int all(const uint8_t *p,unsigned n,unsigned value)
{
    while(n--) if(*p++!=value) return 0;
    return 1;
}

/* Marker inventory only. Never use as proof of payload integrity. */
static void inventory(unsigned b)
{
    const uint8_t *p=base(b)+END;
    unsigned state=INVALID;
    if(all(p,AB_PAGE,0)){
        state=all(p+AB_PAGE,2*AB_PAGE,0) ? GOOD :
              all(p+AB_PAGE,2*AB_PAGE,255) ? PENDING : TRIED;
    }
    status.state[b]=state;
    status.version[b]=state ? word(base(b)+8) : 0;
}

void live_init(unsigned bank)
{
    memcpy(key,(const void *)0x143b0008,32);
    status.running=bank;
    inventory(0);
    inventory(1);
}
int live_busy(void)
{
    return status.phase>=UPDATE_CHECK && status.phase<=UPDATE_ROLLBACK;
}
static void phase(unsigned next)
{
    status.phase=next;
    status.percent=pos=0;
}
static int ready(void)
{
    if(status.state[status.running]!=GOOD) return -ENODATA_;
    if(!battery_flash_ok()) return -EAGAIN_;
    if(shutdown_pending || live_busy() || status.phase==UPDATE_RETIRED) return -EBUSY_;
    return 0;
}

int live_start(struct bin_image *img,const unsigned char *hash,const char *version)
{
    int rc=ready();
    if(rc) return rc;
    target=status.running^1;
    if(status.state[target]==PENDING) return -EBUSY_;
    if(!img->disk_path[0] || img->size<=AB_HEADER || img->size>END) return -EINVAL_;
    unsigned parts[3]={0};
    for(unsigned i=0;i<3;i++){
        if(*version<'0'||*version>'9') return -EINVAL_;
        if(*version=='0' && version[1]>='0' && version[1]<='9') return -EINVAL_;
        do {
            parts[i]=10*parts[i]+(*version++-'0');
            if(parts[i]>32767) return -EINVAL_;
        } while(*version>='0' && *version<='9');
        if(*version++!=(i<2?'.':0)) return -EINVAL_;
    }
#ifdef PIOS_NOR_V2
    release=public_release_id(parts[0],parts[1],parts[2]);
#else
    release=release_id(parts[0],parts[1],parts[2]);
#endif
    if(!release || release<=status.version[0] ||
       release<=status.version[1]) return -EINVAL_;
    if(bin_seal_stage(img) || sd_health("kernel") ||
       f_open(&file,img->disk_path,FA_READ)!=FR_OK) return -EIO_;
    bin_hold(img);
    source=img;
    checking_active=1;
    size=word(base(status.running)+12)+AB_HEADER;
    memcpy(expected,hash,32);
    crypto_blake2b_init(&package,32);
    crypto_blake2b_init(&payload,32);
    phase(UPDATE_CHECK);
    return 0;
}

int live_control(unsigned op,struct boot_status *out)
{
    if(op==BOOT_STATUS){
        if(!status.version[status.running]) return -ENODATA_;
        *out=status;
        return 0;
    }
    if(op!=BOOT_ROLLBACK) return -EINVAL_;
    int rc=ready();
    if(rc) return rc;
    target=status.running^1;
    if(status.state[target]!=GOOD && status.state[target]!=PENDING) return -ENOENT_;
    unsigned len=word(base(target)+12);
    if(!len || len>END-AB_HEADER) return -EIO_;
    size=len+AB_HEADER;
    crypto_blake2b_init(&payload,32);
    checking_active=0;
    phase(UPDATE_ROLLBACK);
    return 0;
}

static int close_source(void)
{
    if(!source) return 0;
    int rc=f_close(&file);
    bin_release(source);
    source=NULL;
    return rc;
}

static int step(void)
{
    unsigned n;
    if(!battery_flash_ok() || size<=AB_HEADER || size>END) return -1;
    if(status.phase==UPDATE_ERASE){
        unsigned off=SLOT_SIZE-pos-SECTOR;
        if(flash_masked(target,off,NULL,SECTOR) || !all(base(target)+off,SECTOR,255))
            return -1;
        if(!pos) inventory(target);
        pos+=SECTOR;
        status.percent=100*pos/SLOT_SIZE;
        if(pos==SLOT_SIZE) phase(UPDATE_WRITE);
        return 0;
    }
    n=size-pos;
    if(n>AB_PAGE) n=AB_PAGE;
    const uint8_t *data=base(checking_active ? status.running : target)+pos;
    if(!checking_active && (status.phase==UPDATE_CHECK || status.phase==UPDATE_WRITE)){
        UINT got;
        if(f_read(&file,page,n,&got)!=FR_OK || got!=n) return -1;
        data=page;
    }
    if(status.phase==UPDATE_WRITE){
        if(flash_masked(target,pos,page,n)) return -1;
    } else {
        unsigned skip=pos ? 0 : AB_HEADER;
        if(!pos){
            if(status.phase==UPDATE_VERIFY){
                if(memcmp(header,data,AB_HEADER)) return -1;
            } else {
                if(!ab_header_ok(data,size,key)) return -1;
                memcpy(header,data,AB_HEADER);
            }
        }
        if(!checking_active && status.phase==UPDATE_CHECK) crypto_blake2b_update(&package,data,n);
        crypto_blake2b_update(&payload,data+skip,n-skip);
    }
    pos+=n;
    status.percent=100*pos/size;
    if(status.phase==UPDATE_CHECK) status.percent=status.percent/2+(checking_active ? 0 : 50);
    if(pos<size) return 0;
    if(status.phase==UPDATE_WRITE){
        if(close_source()) return -1;
        crypto_blake2b_init(&payload,32);
        phase(UPDATE_VERIFY);
        return 0;
    }
    uint8_t digest[32];
    crypto_blake2b_final(&payload,digest);
    if(crypto_verify32(digest,header+16)) return -1;
    if(checking_active){
        checking_active=0;
        size=source->size;
        pos=0;
        crypto_blake2b_init(&payload,32);
        return 0;
    }
    if(status.phase==UPDATE_CHECK){
        crypto_blake2b_final(&package,digest);
        if(crypto_verify32(digest,expected) || word(header+8)!=release ||
           f_lseek(&file,0)!=FR_OK || flash_masked(target,0,NULL,0)) return -1;
        phase(UPDATE_ERASE);
        return 0;
    }
    memset(page,0,sizeof page);
    if(status.phase==UPDATE_ROLLBACK){
        if(flash_masked(target,0,NULL,0)) return -1;
        if(status.state[target]==PENDING){
            /* Consume an unbooted trial without touching the confirmed slot. */
            if(flash_masked(target,END+AB_PAGE,page,AB_PAGE)) return -1;
            inventory(target);
            if(status.state[target]!=TRIED) return -1;
            phase(UPDATE_IDLE);
        } else {
            /* Existing loader always chooses the highest confirmed release.
             * Retire it only after authenticating the entire fallback. */
            unsigned old=status.running;
            if(flash_masked(old,SLOT_SIZE-SECTOR,NULL,SECTOR) ||
               !all(base(old)+SLOT_SIZE-SECTOR,SECTOR,255)) return -1;
            status.state[old]=INVALID;
            phase(UPDATE_RETIRED);
        }
    } else {
        if(!all(base(target)+END,AB_TRAILER,255) ||
           flash_masked(target,END,page,AB_PAGE)) return -1;
        inventory(target);
        if(status.state[target]!=PENDING) return -1;
        phase(UPDATE_PENDING);
    }
    return 0;
}

void ab_live_tick(void)
{
    if(!live_busy()) return;
    if(step()){
        close_source();
        inventory(0);
        inventory(1);
        const char *where[]={"idle","check","erase","write","verify","rollback"};
        klog("update",where[status.phase],battery_flash_ok() ? "failed" : "battery unsafe");
        phase(UPDATE_FAILED);
    } else if(!live_busy()) klog("update","done","check bootctl status");
}
