/* Real update worker + signatures, with disposable mapped slot and SD models. */
#define _GNU_SOURCE
#include <sys/mman.h>
#include <assert.h>
#include <string.h>
#include <stdio.h>
#include "boot/vita/board.h"
#include "pios/bootctl.h"
#include "pios/bin.h"
#include "pios/pkg.h"
#include "pios/storage.h"
#include "crypto/monocypher.h"

#ifdef TEST_FULL_BANK
#define BLOB_BYTES (SLOT_SIZE-AB_TRAILER)
#else
#define BLOB_BYTES (AB_HEADER+2345)
#endif
enum { FLASH_OPS=SLOT_SIZE/4096 + (BLOB_BYTES+AB_PAGE-1)/AB_PAGE + 1 };
static uint8_t *bank[2], sk[64], pk[32], blob[BLOB_BYTES], digest[32];
static unsigned cursor, operations, fault, corrupt, reads;
static struct bin_image img={.disk_path="test",.size=sizeof blob,.refs=1};
int shutdown_pending;
static int power=1;
int battery_flash_ok(void){return power;}
void klog(const char *a,const char *b,const char *c){ (void)a;(void)b;(void)c; }
int sd_health(const char *s){ (void)s;return 0; }
int bin_seal_stage(struct bin_image *i){ assert(i==&img); return 0; }
void bin_hold(struct bin_image *i){ i->refs++; }
void bin_release(struct bin_image *i){ i->refs--; }
FRESULT f_open(FIL *f,const TCHAR *s,BYTE mode)
{
    (void)f;(void)s;assert(mode==FA_READ);cursor=reads=0;return FR_OK;
}
FRESULT f_close(FIL *f){(void)f;return FR_OK;}
FRESULT f_lseek(FIL *f,FSIZE_t o){(void)f;cursor=o;reads++;return FR_OK;}
FRESULT f_read(FIL *f,void *p,UINT n,UINT *got)
{
    (void)f;
    assert(cursor+n<=sizeof blob);
    memcpy(p,blob+cursor,n);
    if(corrupt && reads && !cursor) ((unsigned char *)p)[120]^=1;
    *got=n;cursor+=n;return FR_OK;
}
int flash_masked(unsigned b,unsigned off,const uint8_t *data,unsigned n)
{
    if(!n) return 0;
    assert(b<2 && off+n<=SLOT_SIZE);
    if(++operations==fault) return -1;
    if(!data){
        assert(n==4096 && off%4096==0);
        memset(bank[b]+off,255,n);
    } else {
        assert(n<=AB_PAGE);
        for(unsigned j=0;j<n;j++) bank[b][off+j]&=data[j];
    }
    return 0;
}
static void sign_image(unsigned release)
{
    unsigned len=sizeof blob-AB_HEADER;
#ifdef PIOS_NOR_V2
    memcpy(blob,"VITA4AB2",8);
    memcpy(blob+AB_HEADER+4,"VITA4AB2",8);
#else
    memcpy(blob,"VITA4AB1",8);
#endif
    memcpy(blob+8,&release,4);memcpy(blob+12,&len,4);
    crypto_blake2b(blob+16,32,blob+AB_HEADER,len);
    crypto_eddsa_sign(blob+48,sk,blob,48);
    crypto_blake2b(digest,32,blob,sizeof blob);
}
static unsigned finish(void)
{
    struct boot_status s;
    for(int i=0;live_busy();i++){
        unsigned prev=operations;
        ab_live_tick();
        assert(operations-prev<=1 && i<FLASH_OPS*5+100);
    }
    assert(img.refs==1 && live_control(BOOT_STATUS,&s)==0);
    return s.phase;
}
static int chosen(void){return ab_choose(bank[0],bank[1],SLOT_SIZE,pk,0);}
/* The signed catalog and FatFs are fixtures. Exercise the real ticket
 * receiver and the lifetime transition from download to flash worker. */
unsigned heap_bytes;
int repo_enabled(void){return 1;}
unsigned repo_limit(void){return SLOT_SIZE;}
const uint8_t *repo_record(const char *name){return !strcmp(name,"kernel") ? digest : NULL;}
int repo_matches(const uint8_t *record,unsigned len,const uint8_t *hash)
{
    return len==sizeof blob && !memcmp(record,hash,32);
}
const char *repo_version(const uint8_t *record){assert(record==digest);return "12.0.1";}
int repo_accept_index(uint8_t *data,unsigned n){(void)data;(void)n;return -1;}
int bin_alloc(unsigned len,struct bin_image **out)
{
    assert(len==sizeof blob);
    *out=&img;bin_hold(&img);return 0;
}
int bin_write(struct bin_image *i,unsigned off,const void *data,unsigned len)
{
    assert(i==&img && !memcmp(blob+off,data,len));return 0;
}
int bin_verify(struct bin_image *i,const uint8_t hash[32])
{
    (void)i;(void)hash;assert(0);return -1;
}
int bin_can_publish(const char *name,int update)
{
    (void)name;(void)update;assert(0);return -1;
}
static void receive_kernel(void)
{
    char begin[100];
    int n=sprintf(begin,"begin %u ",(unsigned)sizeof blob);
    for(unsigned i=0;i<32;i++) sprintf(begin+n+2*i,"%02x",digest[i]);
    assert(!pkg_receive(5,"kernel",1,begin));
    for(unsigned off=0;off<sizeof blob;off+=PKG_FRAGMENT){
        unsigned count=sizeof blob-off;
        assert(!pkg_write(5,off,blob+off,count>PKG_FRAGMENT ? PKG_FRAGMENT : count));
    }
    assert(pkg_receive(5,"kernel",1,"end")==1);
    pkg_discard(5);
    assert(live_busy() && img.refs==2);
}

int main(void)
{
    uint8_t seed[32]={1};
    crypto_eddsa_key_pair(sk,pk,seed);
    bank[0]=mmap((void *)SLOT_ADDR(0),SLOT_SIZE*2,3,MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED_NOREPLACE,-1,0);
    assert(bank[0]==(void *)SLOT_ADDR(0));
    bank[1]=bank[0]+SLOT_SIZE;
    void *token=mmap((void *)0x143b0000,4096,3,MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED_NOREPLACE,-1,0);
    assert(token==(void *)0x143b0000);
    memcpy((uint8_t *)token+8,pk,32);
#ifdef PIOS_NOR_V2
    sign_image(0xc0010000u);
#else
    sign_image(1);
#endif
    memcpy(bank[0],blob,sizeof blob);
    memset(bank[1],255,SLOT_SIZE);
    live_init(0);
    assert(live_start(&img,digest,"1.0.0")<0);
#ifdef PIOS_NOR_V2
    sign_image(0xc0020000u);
#else
    sign_image(2);
#endif
    blob[48]^=1;
    assert(!live_start(&img,digest,"2.0.0"));
    assert(finish()==UPDATE_FAILED && !operations);
    blob[48]^=1;
    digest[0]^=1;
    assert(!live_start(&img,digest,"2.0.0"));
    assert(finish()==UPDATE_FAILED && !operations);
    digest[0]^=1;
    bank[0][123]^=1;
    assert(!live_start(&img,digest,"2.0.0"));
    assert(finish()==UPDATE_FAILED && !operations);
    bank[0][123]^=1;
    power=0;
    assert(live_start(&img,digest,"2.0.0")<0);
    power=1;
#ifndef TEST_FULL_BANK
    for(fault=1;fault<=FLASH_OPS;fault++){
        operations=0;
        assert(!live_start(&img,digest,"2.0.0"));
        assert(live_start(&img,digest,"2.0.0")<0);
        assert(finish()==UPDATE_FAILED && chosen()==0);
    }
    assert(operations==FLASH_OPS);
#endif
    fault=0;corrupt=1;
    assert(!live_start(&img,digest,"2.0.0"));
    assert(finish()==UPDATE_FAILED && chosen()==0);
    corrupt=0;
    assert(!live_start(&img,digest,"2.0.0"));
    assert(finish()==UPDATE_PENDING && chosen()==1);
    assert(!live_control(BOOT_ROLLBACK,NULL));
    assert(finish()==UPDATE_IDLE && chosen()==0);
    live_init(0);
#ifdef PIOS_NOR_V2
    sign_image(0xc00c0001u);
#else
    sign_image(0x800c0001u);
#endif
    assert(live_start(&img,digest,"12.0.256")<0);
    assert(live_start(&img,digest,"12.01.0")<0);
    assert(!live_start(&img,digest,"12.1.0"));
    assert(finish()==UPDATE_FAILED && chosen()==0);
    receive_kernel();
    assert(finish()==UPDATE_PENDING && chosen()==1);
    memset(bank[1]+SLOT_SIZE-AB_TRAILER,0,AB_TRAILER);
    live_init(1);
    bank[0][123]^=1;
    assert(!live_control(BOOT_ROLLBACK,NULL));
    assert(finish()==UPDATE_FAILED && chosen()==1);
    bank[0][123]^=1;
    assert(!live_control(BOOT_ROLLBACK,NULL));
    assert(finish()==UPDATE_RETIRED && chosen()==0);
#ifndef TEST_FULL_BANK
    printf("PASS live update: %u flash faults, SD change, signatures, rollback\n",FLASH_OPS);
#else
    printf("PASS full signed update: %u bytes, SD change, signatures, rollback\n",(unsigned)sizeof blob);
#endif
}
