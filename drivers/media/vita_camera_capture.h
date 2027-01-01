#pragma once
#include <stdint.h>
#include <stddef.h>
#include "vita_camera_probe.h"

/* A single, exclusive RAM-only GC6153/DCAM capture. Each DMA plane has
 * a full spare plane plus guards; the image is not valid on error. */
#define CAMERA_W 240u
#define CAMERA_H 320u
#define CAMERA_PIXELS (CAMERA_W*CAMERA_H)
#define CAMERA_PLANE_BYTES (2u*CAMERA_PIXELS)
#define CAMERA_GUARD 64u
#define CAMERA_DMA_BYTES (2u*CAMERA_PLANE_BYTES+3u*CAMERA_GUARD)
#define CAMERA_Y_OFFSET CAMERA_GUARD
#define CAMERA_UV_OFFSET (2u*CAMERA_GUARD+CAMERA_PLANE_BYTES)
#define GC6153_PAIRS 132u
struct camera_capture_config {
    const uint8_t (*pairs)[2];
    unsigned count;
    uint8_t *buffer;
    uint32_t dma;
    /* Flush before enabling DMA, invalidate only after stop. */
    void (*sync)(void *,void *,size_t,int);
};
struct camera_capture_result {
    unsigned writes, stage, status, irq, elapsed, guard, restore;
    unsigned attempts,first_ymin,first_ymax,first_uvmin,first_uvmax,extra_warmup;
    unsigned yrows, uvrows, ymin, ymax, uvmin, uvmax, checksum;
    uint32_t gate,reset,irq_enable;
    uint32_t route_before[5],route_after[5],control,mode,size,source,sampling,input_size;
    /* Elapsed ms when raw status bits 0..4 were first polled (meaningful
     * only for bits set in status), and the longest gap between polls. */
    unsigned seen[5],poll_gap;
    int result;
};
/* Asynchronous form for resident kernel: begin/poll return 1 pending,
 * 0 complete, negative failure. Cancel restores owned hardware. */
struct camera_dcam_job {
    const struct camera_io *io;
    const struct camera_capture_config *cfg;
    struct camera_capture_result *r;
    uint32_t deadline, started_ms, timeout_ms, polled_ms;
    unsigned active, started, diagnostic;
};
int vita_camera_frame_begin(struct camera_dcam_job *,const struct camera_io *,const struct camera_capture_config *,struct camera_capture_result *,uint32_t now,unsigned skip);
int vita_camera_frame_poll(struct camera_dcam_job *,uint32_t now);
int vita_camera_frame_cancel(struct camera_dcam_job *);
/* Board-specific setup while GC6153 powered on and identified. */
int vita_camera_frame(const struct camera_io *,const struct camera_capture_config *,struct camera_capture_result *);
int vita_camera_capture(const struct camera_io *,struct camera_probe_result *,const struct camera_capture_config *,struct camera_capture_result *);
