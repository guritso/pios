#pragma once
#include <stdint.h>

/* Private resident API; one owner. Not exported over the remote link. */
enum sd_ro_result {
    SD_RO_OK = 0, SD_RO_PENDING = 1,
    SD_RO_BUSY = -1, SD_RO_NO_REPLY = -2, SD_RO_UNSUPPORTED = -3,
    SD_RO_IO = -4, SD_RO_POWER = -5, SD_RO_RANGE = -6,
    SD_RO_RESTORE = -7, SD_RO_NOT_READY = -8, SD_RO_PLATFORM = -9
};

/* Called by media_open on first access, once per millisecond while pending.
 * Close on exit, cancellation, mount failure or before a resident replacement.
 * SD_RO_RESTORE disables card access until reboot. */
int sd_ro_init(void);
int sd_ro_close(void);
int sd_ro_status(void);

/* First failing operation in the last attempt. Low nibble is -sd_ro_result;
 * upper fields encode only the driver step, command index and masked signals.
 * Survives sd_ro_close(). Cleared by a new init unless restoration failed.
 * No card data, LBA, address, response, or identifier is retained. */
uint32_t sd_ro_fault(uint32_t *sequence);
uint32_t sd_ro_sectors(void);

/* FAT callback. ctx is unused; discard dst on every non-zero result.
 * A transfer failure unmounts the card. The caller must drop its FAT cache. */
int sd_ro_read(void *ctx, uint32_t lba, uint8_t dst[512]);

#if PI_SD_WRITE_TRIAL
/* Experimental, exclusive caller. On I/O failure the controller is released;
 * the target sector may already have changed. Never retry a failed write. */
int sd_trial_write(void *ctx, uint32_t lba, const uint8_t src[512]);
#endif

/* Serialized block requests. Buffers must remain valid until completion.
 * A write includes the programming barrier and a separate readback. */
enum { SD_BATCH = 8 };
int sd_batch_start(uint32_t lba, unsigned count, const uint8_t *src, uint8_t *dst);
int sd_batch_poll(void);
int media_submit(unsigned lba, unsigned count, const uint8_t *src, uint8_t *dst);
int media_poll(void);
int media_wait(void);
struct sd_latency {
    unsigned requests, sectors, total_ms, max_ms, errors, batches;
};
extern struct sd_latency sd_latency[2];
void media_track(int *status);
