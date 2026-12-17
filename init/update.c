#include "update.h"

static uint32_t little_endian(const uint8_t *bytes)
{
    return bytes[0] | ((uint32_t)bytes[1] << 8) |
           ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

static uint32_t crc32_byte(uint32_t crc, uint8_t byte)
{
    crc ^= byte;
    for (unsigned bit = 0; bit < 8; ++bit)
        crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
    return crc;
}

enum update_result update_receive(update_read read_bytes, void *link,
                                  uint8_t *staging, uint32_t capacity,
                                  uint32_t *ready_size,
                                  void (*progress)(uint32_t received, uint32_t total))
{
    *ready_size = 0;
    uint8_t header[12];
    unsigned offset = 0;
    while (offset < sizeof header) {
        unsigned remaining = sizeof header - offset;
        int count = read_bytes(link, header + offset, remaining);
        if (count <= 0 || (unsigned)count > remaining)
            return UPDATE_INTERRUPTED;
        offset += count;
    }

    if (header[0] != 'V' || header[1] != 'I' ||
        header[2] != 'V' || header[3] != '1')
        return UPDATE_BAD_HEADER;

    uint32_t size = little_endian(header + 4);
    if (!size || size > capacity)
        return UPDATE_BAD_SIZE;

    uint32_t crc = 0xffffffffu;
    offset = 0;
    while (offset < size) {
        unsigned request = size - offset;
        if (request > 1024)
            request = 1024;
        int count = read_bytes(link, staging + offset, request);
        if (count <= 0 || (unsigned)count > request)
            return UPDATE_INTERRUPTED;
        for (int i = 0; i < count; ++i)
            crc = crc32_byte(crc, staging[offset++]);
        if (progress)
            progress(offset, size);
    }
    if (~crc != little_endian(header + 8))
        return UPDATE_BAD_CRC;

    *ready_size = size;
    return UPDATE_READY;
}

uint32_t update_crc(const uint8_t *data, unsigned length)
{
    uint32_t crc = 0xffffffffu;
    for (unsigned i = 0; i < length; ++i)
        crc = crc32_byte(crc, data[i]);
    return ~crc;
}
