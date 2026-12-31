#pragma once
/* Only a verified hardware rollback permits bounded retries of a request
 * that started warm. An initial cold sensor failure remains a hard error.
 * Geometry mismatch, fence corruption and restoration faults never retry. */
#define VIDEO_MAX_RETRIES 3u
static inline int video_retry_allowed(int rc,unsigned warm,unsigned previous,
                                      unsigned guard,unsigned restore,
                                      int sensor_restore,unsigned board_active,
                                      unsigned dcam_active)
{
    return (warm||previous)&&previous<VIDEO_MAX_RETRIES&&!guard&&!restore&&!sensor_restore&&board_active&&!dcam_active&&
           (rc==-24||rc==-25||rc==-28);
}
