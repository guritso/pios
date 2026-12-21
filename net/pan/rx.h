/* Single-core H4 ingress. Both capture and pop run with IRQ masked. */
#pragma once
#include <stdint.h>
enum { RX_DEPTH = 8, RX_BYTES = 500 };
struct rx_slot {
    _Alignas(4) uint8_t bytes[RX_BYTES];
    uint16_t size;
    uint8_t hint;
    unsigned sum;
};
static struct rx_slot rx_queue[RX_DEPTH];
static unsigned rx_head, rx_count, rx_peak, rx_slots, rx_bytes;

static void rx_capture(void)
{
    if (rx_count == RX_DEPTH) return;
    unsigned n = rx_begin();
    if (!n) return;
    struct rx_slot *s = &rx_queue[(rx_head + rx_count) % RX_DEPTH];
    unsigned i = 0;
    for (; i + 4 <= n; i += 4) {
        uint32_t word = bt_receive_word(i);
        __builtin_memcpy(s->bytes + i, &word, 4);
    }
    for (; i < n; i++) s->bytes[i] = bt_receive_byte(i);
    s->size = n;
    s->sum = read_result(s->bytes, n, &s->hint);
    bt_receive_end();
    rx_slots++;
    rx_bytes += n;
    if (++rx_count > rx_peak) rx_peak = rx_count;
}

static void rx_pop(void)
{
    rx_head = (rx_head + 1) % RX_DEPTH;
    rx_count--;
}
