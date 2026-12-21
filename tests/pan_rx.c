#include <assert.h>
#include <stdint.h>

static unsigned ack, pending;
static unsigned bt_receive_begin(void) { return pending; }
static uint8_t bt_receive_byte(unsigned i) { return ack + i; }
static uint32_t bt_receive_word(unsigned i)
{
    assert(!(i & 3) && i + 4 <= pending);
    uint32_t w = 0;
    for (unsigned j = 0; j < 4; j++)
        w |= (uint32_t)bt_receive_byte(i + j) << (8 * j);
    return w;
}
static void bt_receive_end(void) { ack++; pending = 0; }

#define rx_begin bt_receive_begin
static unsigned read_result(const uint8_t *p,unsigned n,uint8_t *hint)
{
    (void)p; (void)n; *hint=0; return 0;
}
#include "rx.h"

int main(void)
{
    rx_capture();
    assert(!rx_count && !ack);
    for (unsigned i = 0; i < RX_DEPTH; i++) {
        pending = RX_BYTES;
        rx_capture();
    }
    pending = 17;
    rx_capture();
    assert(pending == 17 && ack == RX_DEPTH && rx_peak == RX_DEPTH);
    for (unsigned i = 0; i <= RX_DEPTH; i++) {
        struct rx_slot *s = &rx_queue[rx_head];
        assert(rx_count && s->size == (i == RX_DEPTH ? 17 : RX_BYTES));
        for (unsigned j = 0; j < s->size; j++)
            assert(s->bytes[j] == (uint8_t)(i + j));
        rx_pop();
        rx_capture();
    }
    assert(!rx_count && rx_slots == RX_DEPTH + 1 && ack == rx_slots);
    assert(rx_bytes == RX_DEPTH * RX_BYTES + 17);
}
