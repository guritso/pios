#pragma once
#include <stdint.h>

/* ARM and host wire format: little endian, no native pointers on disk.
 * The three marker pages follow the signed image in separate program units.
 * Slot boundaries are provided by the board, never by the update. */
enum { AB_HEADER = 112, AB_PAGE = 512, AB_TRAILER = 3 * AB_PAGE };
enum ab_state { INVALID, PENDING, TRIED, GOOD };
struct ab_slot { uint32_t version, state; };
int ab_header_ok(const uint8_t *header, uint32_t size, const uint8_t key[32]);
int ab_verify(const uint8_t *image, uint32_t size, const uint8_t key[32]);
struct ab_slot ab_inspect(const uint8_t *base, uint32_t capacity, const uint8_t key[32]);
int ab_select(struct ab_slot a, struct ab_slot b, int confirmed_only);
int ab_choose(const uint8_t *a, const uint8_t *b, uint32_t size,
              const uint8_t *key, int confirmed_only);
