#include "vita_camera_capture.h"
#include <string.h>

/* USER: 0800524e, 08005394, ARM: 0400fc48, 0400fe7c..0400ffdc,
 * 04010aec, 04010e54, 04010e84, 04011114..04011218, 040105c8.
 * No JPEG or scaler coefficients, IRQ handler, pin scan, or NOR/SD I/O. */
#define AHB 0x20500080u
#define RST 0x20500040u
#define CAM_CLK 0x20500160u
#define AUX 0x8d200040u
#define DCAM 0x20200000u
#define D(off) (DCAM+(off))
#define IRQ_DONE (1u<<4)
#define IRQ_ERRORS ((1u<<5)|(1u<<6)|(1u<<7)|(1u<<10))
#define IRQ_ALL 0x47fu
static const uint32_t route[]={0x8c00015cu,0x8c000170u,0x8c000164u,CAM_CLK,AUX};
#define RD(a) io->read(io->ctx,(a))
#define WR(a,v) io->write(io->ctx,(a),(v))
#define WAIT(ms) io->delay(io->ctx,(ms))
static int masked(const struct camera_io *io,uint32_t a,uint32_t mask,uint32_t val)
{
    WR(a,(RD(a)&~mask)|(val&mask));
    return (RD(a)&mask)==(val&mask)?0:-1;
}
/* Aligned word sentinel is deliberately nonuniform within every row.
 * A flat dark frame cannot match its repeating four-byte sequence. The
 * entire oversized DMA region is still seeded/checked, not just fences.
 * may_alias permits the aligned byte-array storage to be accessed by word. */
typedef uint32_t marker_word __attribute__((may_alias));
#define MARKER UINT32_C(0x3cc3a55a)
_Static_assert((CAMERA_DMA_BYTES%4u)==0 && (CAMERA_W%4u)==0 &&
               (CAMERA_Y_OFFSET%4u)==0 && (CAMERA_UV_OFFSET%4u)==0,
               "camera DMA marker alignment");
static void seed(uint8_t *b)
{
    marker_word *p=(marker_word *)(void *)b;
    for(unsigned i=0;i<CAMERA_DMA_BYTES/4u;i++)p[i]=MARKER;
}
static int changed(const uint8_t *b,unsigned start,unsigned n)
{
    const marker_word *p=(const marker_word *)(const void *)(b+start);
    for(unsigned i=0;i<n/4u;i++)if(p[i]!=MARKER)return 1;
    return 0;
}
static void inspect(const uint8_t *b,struct camera_capture_result *r,int diagnostic,int complete)
{
    r->guard=0;
    if(changed(b,0,CAMERA_Y_OFFSET))r->guard|=1u;
    if(changed(b,CAMERA_Y_OFFSET+CAMERA_PIXELS,CAMERA_PLANE_BYTES-CAMERA_PIXELS+CAMERA_GUARD))r->guard|=2u;
    if(changed(b,CAMERA_UV_OFFSET+CAMERA_PIXELS,CAMERA_PLANE_BYTES-CAMERA_PIXELS+CAMERA_GUARD))r->guard|=4u;
    /* An unfinished resident frame is never readable. It still must pass
       the full spare/guard test before the pages can be released. */
    if(!diagnostic&&(!complete||r->guard))return;
    for(unsigned row=0;row<CAMERA_H;row++){
        unsigned y=CAMERA_Y_OFFSET+row*CAMERA_W,uv=CAMERA_UV_OFFSET+row*CAMERA_W;
        r->yrows+=changed(b,y,CAMERA_W);r->uvrows+=changed(b,uv,CAMERA_W);
    }
    r->ymin=255;
    const uint8_t *y=b+CAMERA_Y_OFFSET;
    for(unsigned i=0;i<CAMERA_PIXELS;i++){
        unsigned a=y[i];
        if(a<r->ymin)r->ymin=a;
        if(a>r->ymax)r->ymax=a;
    }
    /* The diagnostic exports an FNV over the exact full planes; resident
       playback uses only luma range and complete-row/fence verification. */
    if(diagnostic){
        const uint8_t *uv=b+CAMERA_UV_OFFSET;
        r->uvmin=255;r->checksum=2166136261u;
        for(unsigned i=0;i<CAMERA_PIXELS;i++){
            unsigned a=uv[i];
            if(a<r->uvmin)r->uvmin=a;
            if(a>r->uvmax)r->uvmax=a;
            r->checksum=(r->checksum^y[i])*16777619u;
        }
        for(unsigned i=0;i<CAMERA_PIXELS;i++)r->checksum=(r->checksum^uv[i])*16777619u;
    }
}
static int finish(struct camera_dcam_job *job,int rc,int opened)
{
    const struct camera_io *io=job->io;
    const struct camera_capture_config *cfg=job->cfg;
    struct camera_capture_result *r=job->r;
    if(opened){
    r->control=RD(D(0));r->mode=RD(D(0x100));r->size=RD(D(0x0c));r->source=RD(D(0x10c));
    /* Stop even on errors. Do not inspect RAM until DCAM has been reset
       and its AHB gate is off. Gate ownership was verified above. */
    WR(D(0),RD(D(0))&~0x20u); WR(D(4),RD(D(4))&~2u);
    WR(D(0x28),0);WR(D(0x24),0xffffu);WAIT(1);
    WR(RST+0x1000,6);WR(RST+0x2000,6);
    }
    WR(AHB+0x2000,2);
    for(unsigned i=0;i<5;i++){
        uint32_t mask=i<3?0x30u:i==3?3u:7u;
        if(masked(io,route[i],mask,r->route_before[i]))r->restore|=1u<<i;
        r->route_after[i]=RD(route[i]);
    }
    if((RD(AHB)&2u)||(RD(RST)&6u))r->restore|=32u;
    job->active=job->started=0;
    if(r->restore)return -26;
    cfg->sync(io->ctx,cfg->buffer,CAMERA_DMA_BYTES,1);
    inspect(cfg->buffer,r,job->diagnostic,!rc);
    if(r->guard)return -27;
    if(!rc&&(r->yrows!=CAMERA_H||r->uvrows!=CAMERA_H))rc=-28;
    return rc;
}

int vita_camera_frame_begin(struct camera_dcam_job *job,const struct camera_io *io,const struct camera_capture_config *cfg,struct camera_capture_result *r,uint32_t now,unsigned skip)
{
    if(!job||job->active||skip>6u||!io||!cfg||!r||!cfg->buffer||!cfg->sync||(cfg->dma&31u)||
       cfg->dma<0x14000000u||cfg->dma>0x14300000u-CAMERA_DMA_BYTES||
       ((uintptr_t)cfg->buffer&31u))return -20;
    job->io=io;job->cfg=cfg;job->r=r;job->started=0;
    job->timeout_ms=job->diagnostic?5000u:skip>=6u?2500u:1200u;
    r->stage=20;
    /* Exclusivity: USB probe, camera/JPEG gate must be OFF initially. */
    r->gate=RD(AHB);r->reset=RD(RST);r->irq_enable=RD(0x80001008u);
    if((r->gate&2u)||(r->reset&6u)||(r->irq_enable&(1u<<6)))return -21;
    for(unsigned i=0;i<5;i++)r->route_before[i]=RD(route[i]);
    /* Three board signal pads assigned by stock mode 7. Fourth pad MTMS
     * is not changed: the stock route-2 branch leaves it alone. */
    if(r->route_before[0]!=0x2000u||r->route_before[1]!=0x2000u||r->route_before[2]!=0x2000u)return -22;
    job->active=1;
    seed(cfg->buffer);
    cfg->sync(io->ctx,cfg->buffer,CAMERA_DMA_BYTES,0);
    WR(AHB+0x1000,2);
    if(!(RD(AHB)&2u))goto restore;
    WR(RST+0x1000,6); WR(RST+0x2000,6);
    WAIT(1);
    r->stage=21;
    if(RD(D(0))&0x20u)goto stop;
    /* Route selector 2 (the same stock register branch used by SPI
       interface 7); CPU clock AUX selects 104MHz image clock. */
    for(unsigned i=0;i<3;i++)if(masked(io,route[i],0x30u,0x20u))goto stop;
    if(masked(io,CAM_CLK,3u,2u)||masked(io,AUX,7u,3u))goto stop;
    WR(D(0),0); WR(D(0x28),0); WR(D(0x24),0xffffu);
    WR(D(0x14),0xffffu); WR(D(0x60),3); WR(D(0x64),CAMERA_PIXELS*4u);
    /* Stock ARM 0x0401098c mode 1 clears bits 1/2; mode 2 sets
       bit 2 and its CAP_SOF callback rotates an address list.
       The resident interface is a bounded single-shot, not a continuous
       address-list producer. Keep the physical diagnostic's original
       mode 2 until mode 1 has been independently verified on hardware. */
    uint32_t control=job->diagnostic?4u:0u;
    WR(D(0),control);
    /* Exact VITA descriptor -> config -> stock DCAM dispatch:
       08030e70 + 08007816 + 0800524e. GC6153 uses interface 7,
       component order 2, skips 6 startup frames. 04010a94 commands
       0,4,5,6,7 reproduced offline against stock ARM code. */
    WR(D(0x100),0x701);
    WR(D(0x104),skip);
    WR(D(0x104),RD(D(0x104))|0x00400000u);
    WR(D(0x124),CAMERA_W*2u-1u); WR(D(0x108),0);
    WR(D(0x10c),((CAMERA_H-1u)<<16)|(CAMERA_W*2u-1u));
    WR(D(0x110),0);
    const uint32_t size=(CAMERA_H<<16)|CAMERA_W;
    WR(D(0x0c),size); WR(D(0x134),0); WR(D(0x138),size); WR(D(0x10),size);
    WR(D(8),0); /* 0: YUV422, two full Y and UV planes */
    WR(D(0x40),cfg->dma+CAMERA_Y_OFFSET); WR(D(0x44),cfg->dma+CAMERA_UV_OFFSET);
    WR(D(0x130),2); /* no scaler */
    WR(D(0x64),RD(D(0x64))|4u);
    if(RD(D(0x0c))!=size||RD(D(0x10))!=size||RD(D(0x40))!=cfg->dma+CAMERA_Y_OFFSET||
       RD(D(0x44))!=cfg->dma+CAMERA_UV_OFFSET||RD(D(0x100))!=0x701u)goto stop;
    r->sampling=RD(D(0x104));
    /* Bit 22 is written by the stock command, but its silicon readback
       was not established. Neither that flag nor the skip counter
       controls RAM addresses. If the requested skip/decimation fields
       do not read back, use a bounded additional settled-sensor delay
       (6+ frames at the observed ~70ms frame cadence), and record it. */
    if((r->sampling&0x3fu)!=skip)r->extra_warmup=500;
    job->deadline=now+r->extra_warmup;
    return 1;
stop:
    return finish(job,-23,1);
restore:
    return finish(job,-23,0);
}

int vita_camera_frame_poll(struct camera_dcam_job *job,uint32_t now)
{
    if(!job||!job->active)return -20;
    const struct camera_io *io=job->io;
    struct camera_capture_result *r=job->r;
    if(!job->started){
        if((int32_t)(now-job->deadline)<0)return 1;
        r->stage=22;
        /* Stock copy pulse; no CPU IRQ unmask. Poll local raw flags. */
        WR(D(0x24),0xffffu);WR(D(0x28),IRQ_ALL);
        WR(D(4),1);WR(D(4),0);WR(D(4),2);WR(D(0),job->diagnostic?0x24u:0x20u);
        job->started=1;job->started_ms=now;
    }
    uint32_t status=RD(D(0x20));
    r->status|=status;r->irq|=RD(0x80001004u)&(1u<<6);r->elapsed=now-job->started_ms;
    if(status&IRQ_ERRORS)return finish(job,-25,1);
    if(status&IRQ_DONE)return finish(job,0,1);
    if(r->elapsed>=job->timeout_ms)return finish(job,-24,1);
    return 1;
}
int vita_camera_frame_cancel(struct camera_dcam_job *job)
{
    return job&&job->active?finish(job,-29,1):0;
}
int vita_camera_frame(const struct camera_io *io,const struct camera_capture_config *cfg,struct camera_capture_result *r)
{
    struct camera_dcam_job job={.diagnostic=1};
    int rc=vita_camera_frame_begin(&job,io,cfg,r,0,6);
    for(unsigned i=0;rc==1&&i<5502u;i++){
        rc=vita_camera_frame_poll(&job,i);
        if(rc==1)WAIT(1);
    }
    if(rc==1){vita_camera_frame_cancel(&job);return -24;}
    return rc;
}
