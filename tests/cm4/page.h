/* Offline experiment. The address exists only in the Unicorn machines. */
#pragma once
#include <stdint.h>

enum {
    PAGE_ADDR = 0x11080000,
    HEADROOM = 16,
    MTU = 1500,
    ETH = 14,
    BNEP_MAX = 15,
    CAPACITY = HEADROOM + BNEP_MAX + MTU,
};
enum operation { RX = 1, TX = 2, START, NET_IN, NET_OUT, READ, WRITE, TICK };
enum result { WAIT, FRAME, HOST, INVALID, EXPIRED, OK, RETRY };

/* Single producer/consumer. Each doorbell has its own cache line.
 * Only the owner may access data. Keep a private original if fallback is
 * needed. Never recycle an outstanding buffer on timeout. */
struct page {
    uint32_t request, op, size;
    uint8_t local[6], peer[6], reserved[8];
    uint32_t reply, status, start, length;
    uint8_t padding[16];
    uint8_t data[CAPACITY];
};
_Static_assert(__builtin_offsetof(struct page, reply) == 32, "reply alignment");
_Static_assert(__builtin_offsetof(struct page, data) == 64, "payload alignment");
#define shared ((volatile struct page *)PAGE_ADDR)

unsigned translate(unsigned op, unsigned n, unsigned *start, unsigned *size);
unsigned network(unsigned op, unsigned n, unsigned *start, unsigned *size);
