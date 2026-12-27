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

/* Disjoint memory-mapped slots. Board callbacks return zero after durable
 * completion and cache invalidation. Erase must cover only the named slot.
 * All calls are serialized, with RAM buffers outside both slots. */
struct ab_device {
    const uint8_t *slot[2], *key;
    uint32_t capacity;
    int (*erase)(unsigned slot);
    int (*program)(unsigned slot, uint32_t offset, const uint8_t *data, uint32_t n);
};
int ab_install(const struct ab_device *, const uint8_t *image, uint32_t size);
int ab_load(const struct ab_device *, uint8_t *ram, uint32_t available, uint32_t *version);
/* Return the rollback bank from the same verified snapshot used to load. */
int ab_load_boot(const struct ab_device *, uint8_t *ram, uint32_t available,
                 uint32_t *version, int *confirmed);
enum ab_boot_phase {
    AB_BOOT_INSPECT, AB_BOOT_AUTH_BEGIN, AB_BOOT_AUTH_DONE,
    AB_BOOT_COPY_BEGIN, AB_BOOT_COPY_DONE, AB_BOOT_HASH_BEGIN, AB_BOOT_VERIFY_DONE
};
typedef void (*ab_boot_observer)(enum ab_boot_phase);
int ab_load_boot_observed(const struct ab_device *d, uint8_t *ram, uint32_t available,
                         uint32_t *version, int *confirmed, ab_boot_observer observer);

int ab_confirm(const struct ab_device *, unsigned running, uint32_t version);

/* Seekable SD or staged transport. Return zero only after reading all n
 * bytes. The caller owns the handle for the entire two-pass operation. */
typedef int (*ab_read_at)(const void *handle, uint32_t offset, uint8_t *dst, uint32_t n);
int ab_install_stream(const struct ab_device *, ab_read_at read_at,
                      const void *handle, uint32_t size);
