#pragma once
#include <stdint.h>

/* One image per connection. Read returns bytes received, zero on EOF or
 * negative on error/timeout. The caller owns a separate staging buffer. */
typedef int (*update_read)(void *link, uint8_t *data, unsigned length);

enum update_result {
    UPDATE_READY,
    UPDATE_INTERRUPTED,
    UPDATE_BAD_HEADER,
    UPDATE_BAD_SIZE,
    UPDATE_BAD_CRC
};

enum update_result update_receive(update_read read_bytes, void *link,
                                  uint8_t *staging, uint32_t capacity,
                                  uint32_t *ready_size,
                                  void (*progress)(uint32_t received, uint32_t total));

uint32_t update_crc(const uint8_t *data, unsigned length);
