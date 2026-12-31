#pragma once
/* Only a completed hardware rollback permits one cooperative retry of a
 * warm frame. Geometry/configuration mismatch, fence corruption and any
 * unverified restoration are never treated as timing errors. */
static inline int video_retry_allowed(int rc,unsigned warm,unsigned previous,
                                      unsigned guard,unsigned restore,
                                      int sensor_restore,unsigned board_active,
                                      unsigned dcam_active)
{
    return warm&&!previous&&!guard&&!restore&&!sensor_restore&&board_active&&!dcam_active&&
           (rc==-24||rc==-25||rc==-28);
}
