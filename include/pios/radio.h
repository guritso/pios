#pragma once
#include <stdint.h>
#define RADIO_DEVICE "/dev/radio0"
enum { RADIO_TUNE=0x5201, RADIO_SEEK_UP, RADIO_SEEK_DOWN, RADIO_STATUS };
/* Scalar frequency arguments are kHz. STATUS returns -EAGAIN while tuning.
 * read() gives one mono signed PCM period when the same owner has audio0. */
#define RADIO_PERIOD 160u
struct fm_sample { uint32_t khz, rssi_status, input, pilot, offset; };
