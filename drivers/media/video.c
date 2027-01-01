#include "pios.h"
#include "pios/proc.h"
#define PIOS_VIDEO_DRIVER
#include "pios/video.h"
#ifdef PIOS_NOR_V2
#include <string.h>
#include <stdio.h>
#include "syscode.h"
#include "pios/layout.h"
#include "pios/memory.h"
#include "vita_camera_capture.h"
#include "video_stream.h"
#include "video_preview.h"
#include "video_retry.h"
#include "camera.inc" /* private verified stock read, generated in build tree */
#define REG32(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define DMA_PAGES ((CAMERA_DMA_BYTES+PAGE_SIZE-1u)/PAGE_SIZE)
#define VIDEO_RESERVE 16u /* preserve page fault/console and recovery reserve */
#define IDLE_POWEROFF_MS 2500u
#define BOARD_DEADLINE_MS 6000u
#define REQUEST_DEADLINE_MS 8000u
static struct camera_board_session board;
static struct camera_dcam_job dcam;
static struct camera_probe_result sensor;
static struct camera_capture_result frame;
static struct camera_capture_config config;
static int owner, revoked, faulted, error, initialized, warm;
static unsigned state,sequence,cursor,request_ms,ready_ms;
static uintptr_t dma;
static struct pios_video_stats stats;
static uint32_t request_wall,last_ready_wall;
static unsigned reported,retries,recovered;
static uint32_t retry_after;

static uint32_t cam_rd(void *ctx,uint32_t a){(void)ctx;return REG32(a);}
static void cam_wr(void *ctx,uint32_t a,uint32_t v){(void)ctx;REG32(a)=v;}
static int cam_ar(void *ctx,uint32_t a,uint32_t *v)
{
    (void)ctx;
    unsigned n=4096;
    while(!(REG32(0x82000004)&(1u<<21)) && --n){}
    if(!n)return -1;
    uint32_t off=a&0xfffu;
    REG32(0x82000008)=off;
    for(n=4096;n;n--){uint32_t got=REG32(0x8200000c);if((got>>16)==off){*v=got&0xffffu;return 0;}}
    return -1;
}
static int cam_aw(void *ctx,uint32_t a,uint32_t v)
{
    (void)ctx;
    unsigned n=4096;
    while((REG32(0x82000004)&(1u<<22)) && --n){}
    if(!n)return -1;
    REG32(a)=v&0xffffu;
    for(n=4096;n;n--)if(REG32(0x82000004)&(1u<<21))return 0;
    return -1;
}
static void cam_delay(void *ctx,unsigned ms){(void)ctx;sys_wait_ms(ms);}
static void cam_sync(void *ctx,void *buf,size_t n,int after)
{
    (void)ctx;(void)after;
    clean_invalidate_dcache_range(buf,(uint8_t *)buf+n);
}
static const struct camera_io io={cam_rd,cam_wr,cam_ar,cam_aw,cam_delay,0};

static int active_local(int pid)
{
    struct proc *p=proc_by_pid(pid);
    return p && p->state!=PROC_STOPPED && p->state!=PROC_ZOMBIE && p->state!=PROC_UNUSED && tty_camera_visible(p);
}
static int reserve(void)
{
    if(dma)return 0;
    dma=page_alloc_run(MEM_CAMERA,DMA_PAGES,VIDEO_RESERVE,0x14300000u);
    if(!dma)return -ENOMEM_;
    config=(struct camera_capture_config){gc6153_mode0,GC6153_PAIRS,(uint8_t *)dma,(uint32_t)dma,cam_sync};
    return 0;
}
static void release_buffer(void)
{
    /* An unconfirmed DCAM shutdown must quarantine the pages until reboot;
       never return a potentially live DMA target to user allocations. */
    if(!dma||frame.restore)return;
    memset((void *)dma,0,DMA_PAGES*PAGE_SIZE);
    clean_invalidate_dcache_range((void *)dma,(void *)(dma+DMA_PAGES*PAGE_SIZE));
    if(page_free_run(MEM_CAMERA,dma,DMA_PAGES))faulted=1;
    else dma=0;
}
static int powerdown(void)
{
    if(dcam.active)vita_camera_frame_cancel(&dcam);
    int rc=vita_camera_board_stop(&board);
    if(frame.restore||rc||sensor.restore){faulted=1;return -EIO_;}
    initialized=warm=0;
    return 0;
}
static void report_frame_times(const char *event)
{
    char msg[80];
    snprintf(msg,sizeof msg,"raw=%x t0=%u t1=%u t2=%u t3=%u t4=%u end=%u gap=%u",
             frame.status,frame.seen[0],frame.seen[1],frame.seen[2],frame.seen[3],
             frame.seen[4],frame.elapsed,frame.poll_gap);
    klog("video",event,msg);
}
static void report_metrics(void)
{
    if(!stats.frames||reported==stats.frames)return;
    char msg[80];
    snprintf(msg,sizeof msg,"n=%u first=%u gap=%u set=%u dma=%u end=%u rgb=%u retry=%u",
             stats.frames,stats.first_ms,stats.interval_ms,stats.prepare_ms,
             stats.dcam_ms,stats.finish_ms,stats.preview_ms,recovered);
    klog("video","metrics",msg);reported=stats.frames;
}
static void report_frame_error(int rc,int retry)
{
    char msg[80];
    snprintf(msg,sizeof msg,"rc=%d stage=%u raw=%x irq=%x skip=%x retry=%d",
             rc,frame.stage,frame.status,frame.irq,frame.sampling,retry);
    klog("video","frame-error",msg);
    snprintf(msg,sizeof msg,"rows=%u/%u guard=%u restore=%u/%d elapsed=%u input=%x",
             frame.yrows,frame.uvrows,frame.guard,frame.restore,sensor.restore,frame.elapsed,frame.input_size);
    klog("video","frame-check",msg);
    report_frame_times("frame-times");
}
static void stop(int cause)
{
    report_metrics();
    if(powerdown())cause=-EIO_;
    cursor=0;
    release_buffer();
    /* Keep failed restore flags until reboot, including any quarantined RAM. */
    if(!faulted){memset(&frame,0,sizeof frame);memset(&sensor,0,sizeof sensor);}
    error=cause;state=cause?VIDEO_STATE_ERROR:VIDEO_STATE_IDLE;
}
int video_open(int pid)
{
    if(platform!=VITA_BOARD)return -ENODEV_;
    if(pid<=0)return -EINVAL_;
    if(faulted)return -EIO_;
    if(owner)return -EBUSY_;
    owner=pid;revoked=error=0;state=VIDEO_STATE_IDLE;sequence=cursor=0;
    stats=(struct pios_video_stats){.version=1};reported=retries=recovered=0;
    request_wall=last_ready_wall=retry_after=0;
    return 0;
}
int video_control(int pid,unsigned op,unsigned arg,struct pios_video_info *out)
{
    if(!owner||owner!=pid)return -EBADF_;
    if(op==VIDEOIO_GET){
        if(!out)return -EINVAL_;
        *out=(struct pios_video_info){VIDEO_INFO_VERSION,CAMERA_W,CAMERA_H,VIDEO_FORMAT_UYVY,2u*CAMERA_PIXELS,state,sequence,frame.elapsed,error,frame.ymin,frame.ymax};
        return 0;
    }
    if(arg||out)return -EINVAL_;
    if(op==VIDEOIO_STOP){stop(revoked?-EACCES_:0);return faulted?-EIO_:0;}
    if(revoked)return -EACCES_;
    if(faulted)return -EIO_;
    if(!active_local(pid))return state==VIDEO_STATE_IDLE?-EAGAIN_:-EACCES_;
    if(op==VIDEOIO_REWIND){if(state!=VIDEO_STATE_READY)return -EAGAIN_;cursor=0;return 0;}
    if(op!=VIDEOIO_CAPTURE)return -ENOTTY_;
    if(state==VIDEO_STATE_STARTING||state==VIDEO_STATE_CAPTURING)return -EBUSY_;
    if(state==VIDEO_STATE_ERROR)return error?error:-EIO_;
    int rc=reserve();if(rc)return rc;
    request_ms=uptime_ms;request_wall=sys_timer_ms();retries=0;retry_after=0;
    cursor=0;error=0;state=VIDEO_STATE_STARTING;
    return 0;
}
long video_read(int pid,void *dst,unsigned bytes)
{
    if(!owner||owner!=pid)return -EBADF_;
    if(revoked||!active_local(pid))return -EACCES_;
    if(state==VIDEO_STATE_ERROR)return error?error:-EIO_;
    if(state!=VIDEO_STATE_READY)return -EAGAIN_;
    if(!bytes)return 0;
    if(!dst)return -EFAULT_;
    unsigned n=video_pack_uyvy((uint8_t *)dma+CAMERA_Y_OFFSET,(uint8_t *)dma+CAMERA_UV_OFFSET,CAMERA_PIXELS,cursor,dst,bytes);
    cursor+=n;
    return n;
}
int video_preview(int pid,const struct pios_video_preview *q)
{
    if(!owner||owner!=pid)return -EBADF_;
    if(revoked||!active_local(pid))return -EACCES_;
    if(state==VIDEO_STATE_ERROR)return error?error:-EIO_;
    if(state!=VIDEO_STATE_READY)return -EAGAIN_;
    /* The ioctl dispatcher checks the entire writable user mapping before
       entering this routine; exact native geometry bounds every store. */
    if(!q||!q->pixels||(q->pixels&1u)||q->bytes!=40960u||q->rotation>3u||
       !((q->width==160u&&q->height==128u)||(q->width==128u&&q->height==160u)))return -EINVAL_;
    unsigned start=sys_timer_ms();
    video_render_rgb565((uint8_t *)dma+CAMERA_Y_OFFSET,(uint8_t *)dma+CAMERA_UV_OFFSET,
                        q->width,q->height,q->rotation,(uint16_t *)(uintptr_t)q->pixels);
    stats.preview_ms=sys_timer_ms()-start;
    return 0;
}
int video_stats(int pid,struct pios_video_stats *out)
{
    if(!owner||owner!=pid)return -EBADF_;
    if(!out)return -EINVAL_;
    *out=stats;return 0;
}
void video_poll(void)
{
    if(!owner||revoked||state==VIDEO_STATE_IDLE||state==VIDEO_STATE_ERROR)return;
    if(!active_local(owner)){revoked=1;stop(-EACCES_);return;}
    uint32_t now=uptime_ms;
    if((state==VIDEO_STATE_STARTING||state==VIDEO_STATE_CAPTURING)&&
       sys_timer_ms()-request_wall>REQUEST_DEADLINE_MS){
        report_frame_error(-24,0);stop(-ETIMEDOUT_);return;
    }
    if(state==VIDEO_STATE_STARTING){
        if(now-request_ms>BOARD_DEADLINE_MS){stop(-ETIMEDOUT_);return;}
        if(retries&&(int32_t)(now-retry_after)<0)return;
        if(!initialized){
            int rc=board.active?vita_camera_board_poll(&board,now):vita_camera_board_begin(&board,&io,&sensor,gc6153_mode0,GC6153_PAIRS,now);
            if(rc<0){
                char msg[64];snprintf(msg,sizeof msg,"rc=%d stage=%u restore=%d",rc,sensor.stage,sensor.restore);
                klog("video","sensor-error",msg);
                if(sensor.restore)faulted=1;stop(-EIO_);return;
            }
            if(rc>0)return;
            initialized=1;
        }
        memset(&frame,0,sizeof frame);
        unsigned start=sys_timer_ms();
        int rc=vita_camera_frame_begin(&dcam,&io,&config,&frame,now,warm?1u:6u);
        stats.prepare_ms=sys_timer_ms()-start;
        if(rc<0){report_frame_error(rc,0);if(frame.guard)faulted=1;stop(-EIO_);return;}
        state=VIDEO_STATE_CAPTURING;
        return;
    }
    if(state==VIDEO_STATE_CAPTURING){
        unsigned start=sys_timer_ms();
        int rc=vita_camera_frame_poll(&dcam,now);
        if(rc>0)return;
        if(rc<0){
            int retry=video_retry_allowed(rc,retries,frame.guard,frame.restore,
                                          sensor.restore,board.active,dcam.active);
            report_frame_error(rc,retry?(int)retries+1:0);
            if(retry){
                retries++;
                if(video_retry_cold(warm,retries,rc,frame.stage,frame.status)){
                    if(powerdown()){stop(-EIO_);return;}
                    retry_after=now+30u;
                }else retry_after=now+20u;
                request_ms=now;state=VIDEO_STATE_STARTING;return;
            }
            if(frame.guard)faulted=1;
            stop(rc==-24?-ETIMEDOUT_:-EIO_);return;
        }
        if(retries)recovered++;

        unsigned done=sys_timer_ms();
        stats.finish_ms=done-start;stats.dcam_ms=frame.elapsed;
        stats.frames++;
        if(stats.frames==1)stats.first_ms=done-request_wall;
        else stats.interval_ms=done-last_ready_wall;
        last_ready_wall=done;
        /* A few good warm frames to compare against failed ones. */
        if(warm&&stats.frames<=4u)report_frame_times("frame-good");
        warm=1;state=VIDEO_STATE_READY;sequence++;cursor=0;ready_ms=now;
        return;
    }
    if(state==VIDEO_STATE_READY&&board.active&&now-ready_ms>=IDLE_POWEROFF_MS){
        /* Retain only the approved frame, not a powered sensor, if the
           client pauses to save or stops requesting preview frames. */
        if(powerdown())stop(-EIO_);
    }
}
void video_close(int pid)
{
    if(!owner||owner!=pid)return;
    stop(0);owner=revoked=0;
}
void video_shutdown(void){if(owner)video_close(owner);}
#else
/* Non-VITA/stock-less emulation: never fake or access camera hardware. */
int video_open(int pid){(void)pid;return -ENODEV_;}
int video_control(int pid,unsigned op,unsigned arg,struct pios_video_info *out){(void)pid;(void)op;(void)arg;(void)out;return -ENODEV_;}
long video_read(int pid,void *dst,unsigned bytes){(void)pid;(void)dst;(void)bytes;return -ENODEV_;}
int video_preview(int pid,const struct pios_video_preview *q){(void)pid;(void)q;return -ENODEV_;}
int video_stats(int pid,struct pios_video_stats *out){(void)pid;(void)out;return -ENODEV_;}
void video_close(int pid){(void)pid;}
void video_poll(void){}
void video_shutdown(void){}
#endif
