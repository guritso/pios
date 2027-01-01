#pragma once
/* Only a verified hardware rollback permits bounded retries of a frame.
 * Initial sensor setup/configuration failures are not eligible.
 * Geometry mismatch, fence corruption and restoration faults never retry. */
#define VIDEO_MAX_RETRIES 3u
static inline int video_retry_allowed(int rc,unsigned previous,
                                      unsigned guard,unsigned restore,
                                      int sensor_restore,unsigned board_active,
                                      unsigned dcam_active)
{
    return previous<VIDEO_MAX_RETRIES&&!guard&&!restore&&!sensor_restore&&board_active&&!dcam_active&&
           (rc==-24||rc==-25||rc==-28);
}

/* Called only after video_retry_allowed verified the DMA fences and
 * register rollback. Keep the last retry for a full sensor restart. */
static inline int video_retry_cold(int warm,unsigned attempt,int rc,
                                   unsigned stage,unsigned status)
{
    if(!warm || attempt>=VIDEO_MAX_RETRIES)return 1;
    if(attempt==1)return 0;
    return !(rc==-25 && stage==22 && status==0x47);
}
