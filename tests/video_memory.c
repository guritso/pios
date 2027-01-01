#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "pios/memory.h"
#include "pios/layout.h"
#include "pios/proc.h"
#include "../drivers/media/video_stream.h"
#include "../drivers/media/video_preview.h"
#include "../drivers/media/video_retry.h"
#include "pios/video.h"
static unsigned char pool[16*PAGE_SIZE] __attribute__((aligned(PAGE_SIZE)));
static void preview_test(void)
{
    enum { SW=240,SH=320 };
    static uint8_t y[SW*SH],uv[SW*SH];
    static uint16_t out[160*128+2];
    for(unsigned iy=0;iy<SH;iy++)for(unsigned ix=0;ix<SW;ix++){
        unsigned i=iy*SW+ix;
        y[i]=(uint8_t)(17u+ix*3u+iy*7u);
        uv[i]=(uint8_t)((ix&1u)?90u+((iy+ix/2u)%110u):65u+((ix/2u+iy)%135u));
    }
    for(unsigned q=0;q<4;q++)for(unsigned portrait=0;portrait<2;portrait++){
        unsigned w=portrait?128u:160u,h=portrait?160u:128u;
        unsigned rw=q&1u?SH:SW,rh=q&1u?SW:SH,cw=rw,ch=rh;
        if(rw*h>rh*w)cw=rh*w/h;else ch=rw*h/w;
        out[0]=out[160*128+1]=0xe71cu;
        video_render_rgb565(y,uv,w,h,q,out+1);
        for(unsigned dy=0;dy<h;dy++)for(unsigned dx=0;dx<w;dx++){
            unsigned rx=(rw-cw)/2u+dx*cw/w,ry=(rh-ch)/2u+dy*ch/h;
            unsigned sx,sy;
            if(q==0){sx=rx;sy=ry;}
            else if(q==1){sx=ry;sy=SH-1u-rx;}
            else if(q==2){sx=SW-1u-rx;sy=SH-1u-ry;}
            else {sx=SW-1u-ry;sy=rx;}
            unsigned i=sy*SW+sx,c=i&~1u;
            uint16_t expected=video_rgb565(y[i],(int)uv[c]-128,(int)uv[c+1]-128);
            assert(out[1+dy*w+dx]==expected);
        }
        assert(out[0]==0xe71cu&&out[160*128+1]==0xe71cu);
    }
    assert(video_rgb565(0,0,0)==0&&video_rgb565(255,0,0)==0xffffu);
    assert(video_rgb565(128,-128,127)==0xfa80u); /* known saturated red/green */
    assert(sizeof(struct pios_video_preview)==20&&sizeof(struct pios_video_stats)==32);
    puts("Video preview: all four rotations/two panels, exact center crop, chroma pairs and output fences PASS");
}
int main(void)
{
    preview_test();
    for(int rc=-29;rc<=-20;rc++){
        assert(video_start_skip(0,0)==6 && video_start_skip(0,3)==6);
        assert(video_start_skip(1,0)==0 && video_start_skip(1,1)==1);
        assert(video_retry_cold(0,1,rc,22,0x47));
        assert(!video_retry_cold(1,1,rc,22,0x47));
        assert(video_retry_cold(1,2,rc,22,0x47)==(rc!=-25));
        assert(video_retry_cold(1,2,rc,22,0x4f));
        assert(video_retry_cold(1,2,rc,21,0x47));
        assert(video_retry_cold(1,3,rc,22,0x47));
        assert(video_retry_allowed(rc,0,0,0,0,1,0)==(rc==-24||rc==-25||rc==-28));
        assert(video_retry_allowed(rc,1,0,0,0,1,0)==(rc==-24||rc==-25||rc==-28));
        assert(video_retry_allowed(rc,2,0,0,0,1,0)==(rc==-24||rc==-25||rc==-28));
        assert(!video_retry_allowed(rc,3,0,0,0,1,0));
        assert(!video_retry_allowed(rc,0,1,0,0,1,0));
        assert(!video_retry_allowed(rc,0,0,1,0,1,0));
        assert(!video_retry_allowed(rc,0,0,0,-1,1,0));
        assert(!video_retry_allowed(rc,0,0,0,0,0,0));
        assert(!video_retry_allowed(rc,0,0,0,0,1,1));
    }
    puts("Cold/warm frame recovery: only transient errors with safe rollback; three bounded retries PASS");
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
