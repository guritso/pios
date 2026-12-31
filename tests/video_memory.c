#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "pios/memory.h"
#include "pios/layout.h"
#include "pios/proc.h"
#include "../drivers/media/video_stream.h"
static unsigned char pool[16*PAGE_SIZE] __attribute__((aligned(PAGE_SIZE)));
int main(void)
{
    uint8_t y[]={16,123,235,90},uv[]={128,132,72,180},want[]={128,16,132,123,72,235,180,90},out[8];
    for(unsigned off=0;off<=8;off++)for(unsigned n=0;n<=10;n++){
        memset(out,0xff,8);
        unsigned count=video_pack_uyvy(y,uv,4,off,out,n);
        assert(count==(n<8-off?n:8-off));
        assert(!memcmp(out,want+off,count));
        for(unsigned i=count;i<8;i++)assert(out[i]==0xff);
    }
    uintptr_t base=(uintptr_t)pool,end=base+sizeof pool;
    memset(pool,0xff,sizeof pool);page_init(base,end);
    assert(page_alloc_for(MEM_PROCESS)==base);
    uintptr_t a=page_alloc_run(MEM_CAMERA,4,8,end);
    assert(a==base+PAGE_SIZE&&page_free_count()==11);
    for(unsigned i=0;i<4*PAGE_SIZE;i++)assert(!((uint8_t *)a)[i]);
    memset((void *)a,0x77,4*PAGE_SIZE);
    assert(!page_alloc_run(MEM_CAMERA,4,8,end));
    assert(!page_alloc_run(MEM_CAMERA,4,0,base+8*PAGE_SIZE));
    assert(page_free_run(MEM_PROCESS,a,4)<0&&page_free_count()==11);
    assert(!page_free_run(MEM_CAMERA,a,4)&&page_free_count()==15);
    for(unsigned i=0;i<4*PAGE_SIZE;i++)assert(!((uint8_t *)a)[i]);
    assert(page_free_run(MEM_CAMERA,a,4)<0);
    page_free(base);assert(page_free_count()==16);
    uintptr_t all[16];for(unsigned i=0;i<16;i++)all[i]=page_alloc_for(MEM_PROCESS);
    for(unsigned i=0;i<16;i+=2)page_free(all[i]);
    assert(!page_alloc_run(MEM_CAMERA,2,0,end)&&page_free_count()==8);
    puts("Video memory: odd offsets/EOF, bounded reserve, fragmentation, owner and wipe PASS");
}
