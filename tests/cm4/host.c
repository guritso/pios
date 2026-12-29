/* ARM9 end of the experimental queue, single cooperative caller.
 * Simulator memory is coherent. These barriers are NOT hardware cache ops. */
#include "page.h"
#define barrier() __asm__ volatile("" ::: "memory")

static uint32_t submitted;
static int pending, abandoned;

/* reserve() returns a borrowed staging address. A producer that assembles
 * directly there can submit the same pointer without a second packet copy. */
uint32_t reserve(void)
{
    if (pending || (abandoned && shared->reply != submitted))
        return 0;
    barrier();
    return (uint32_t)&shared->data[HEADROOM];
}

int submit(unsigned op, unsigned n, const uint8_t *packet, const uint8_t *addresses)
{
    if (!reserve() || !n || (op < RX || op > TICK) ||
        n > MTU + (op == TX ? ETH : BNEP_MAX))
        return 0;
    abandoned = 0;
    for (unsigned i = 0; i < 6; i++) {
        shared->local[i] = addresses[i];
        shared->peer[i] = addresses[i + 6];
    }
    shared->op = op;
    shared->size = n;
    if (packet != shared->data + HEADROOM) {
        for (unsigned i = 0; i < n; i++)
            shared->data[HEADROOM + i] = packet[i];
    }
    pending = 1;
    barrier();
    shared->request = ++submitted;
    return 1;
}

/* A cancelled request is never delivered, even if already completed.
 * Consume a view before reserve(). Stateful commands may have taken effect;
 * cancellation does not authorize replaying a TCP write. */
unsigned collect(unsigned cancel, unsigned *view)
{
    if (!pending)
        return WAIT;
    if (cancel) {
        pending = 0;
        abandoned = 1;
        return EXPIRED;
    }
    if (shared->reply != submitted)
        return WAIT;
    barrier();
    pending = 0;
    unsigned status = shared->status;
    if (status == OK || status == RETRY)
        return status;
    if (status != FRAME)
        return status == HOST ? HOST : INVALID;
    unsigned start = shared->start, size = shared->length;
    unsigned op = shared->op;
    unsigned min = op == RX ? ETH : op == READ ? 1 : 3;
    if (start > CAPACITY || size > CAPACITY - start || size < min ||
        size > MTU + (op == RX ? ETH : op == READ ? 0 : BNEP_MAX) ||
        (op != READ && op != NET_OUT && start + size != HEADROOM + shared->size))
        return INVALID;
    view[0] = (uint32_t)&shared->data[start];
    view[1] = size;
    return FRAME;
}
