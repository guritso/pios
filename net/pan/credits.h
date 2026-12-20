#pragma once
#include <stdint.h>

/* Number Of Completed Packets, including H4. A completion for an older
 * packet is not proof that the controller consumed the current mailbox.
 * BTstack counts ACL fragments before calling transport.send_packet. */
static inline int acl_drained(const uint8_t *p, unsigned n, unsigned handle,
                              unsigned outstanding)
{
    if (!outstanding || handle > 0xfff || n < 4 || p[0] != 4 ||
        p[1] != 0x13 || p[2] + 3u != n || 4u + 4u * p[3] != n)
        return 0;
    for (unsigned i = 4; i < n; i += 4) {
        unsigned h = p[i] | (p[i + 1] << 8);
        if (h == handle)
            return (p[i + 2] | (unsigned)p[i + 3] << 8) == outstanding;
    }
    return 0;
}
