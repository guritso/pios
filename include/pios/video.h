#pragma once
#include <stdint.h>
#define VIDEO_DEVICE "/dev/video0"
#define VIDEO_INFO_VERSION 1u
#define VIDEO_FORMAT_UYVY UINT32_C(0x59565955)
enum { VIDEOIO_GET=0x5601, VIDEOIO_CAPTURE, VIDEOIO_REWIND, VIDEOIO_STOP, VIDEOIO_PREVIEW, VIDEOIO_STATS };
enum { VIDEO_STATE_IDLE, VIDEO_STATE_STARTING, VIDEO_STATE_CAPTURING, VIDEO_STATE_READY, VIDEO_STATE_ERROR };
/* Exclusive local foreground capture, nonblocking. GET copies this fixed
 * structure; other ioctls take NULL. CAPTURE starts one frame, read returns
 * EAGAIN while pending and 0 at its EOF; REWIND re-reads same READY frame.
 * UYVY = U,Y0,V,Y1 for each two pixels; no padding. STOP discards the frame
 * and powers down. Focus loss revokes and wipes, then close/reopen. */
struct pios_video_info {
    uint32_t version,width,height,pixel_format,frame_bytes,state,sequence,elapsed_ms;
    int32_t error;
    uint32_t y_min,y_max;
};
/* A full-screen crop of the same READY frame, with rotation clockwise in
 * quarters. RGB565 16-bit little endian output; neither cursor nor sequence
 * changes. Native 160x128 / 128x160 only, exactly 40960 output bytes. */
struct pios_video_preview {
    uint32_t width,height,rotation,pixels,bytes;
};
struct pios_video_stats {
    uint32_t version,frames,first_ms,interval_ms,prepare_ms,dcam_ms,finish_ms,preview_ms;
};
#ifdef PIOS_VIDEO_DRIVER
int video_open(int pid);
int video_control(int pid,unsigned op,unsigned arg,struct pios_video_info *out);
long video_read(int pid,void *dst,unsigned bytes);
int video_preview(int pid,const struct pios_video_preview *request);
int video_stats(int pid,struct pios_video_stats *out);
void video_close(int pid);
void video_poll(void);
void video_shutdown(void);
#endif
