#pragma once
#include <stdint.h>
#define RADIO_DEVICE "/dev/radio0"
enum { RADIO_TUNE=0x5201, RADIO_SEEK_UP, RADIO_SEEK_DOWN, RADIO_STATUS, RADIO_STREAM };
/* Scalar frequency arguments are kHz. STATUS returns -EAGAIN while tuning.
 * read() gives signed mono PCM in fragments of up to RADIO_DMA_PERIOD
 * while the same owner has audio0. RADIO_STREAM returns capture counters. */
#define RADIO_PERIOD 160u
#define RADIO_DMA_PERIOD (4u*RADIO_PERIOD)
#define RADIO_STREAM_VERSION 1u
struct radio_stream {
    uint32_t version, active, blocks, samples, delivered, dropped;
    uint32_t irq, polled, elapsed_ms, min_block_ms, max_block_ms, stalls;
    int32_t error;
};
struct fm_sample { uint32_t khz, rssi_status, input, pilot, offset; };
