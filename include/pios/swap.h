#pragma once

/* Called from serialized kernel context (never the timer IRQ). 0 is never
 * a slot handle. A failed store leaves ownership of the resident page
 * with the caller. A load never consumes its slot. */
int swap_enable_ram(unsigned kib);
int swap_enable_sd(const char *path, unsigned kib);
int swap_disable(void);
int swap_is_enabled(void);
int swap_sd_pinned(void);
const char *swap_sd_path(void);
unsigned swap_store(const void *page);
int swap_load(unsigned handle, void *page);
void swap_drop(unsigned handle);

/* KiB: RAM logical pages stored, physical RAM committed to their slabs,
 * configured RAM ceiling, occupied SD slots, configured SD ceiling.
 * A disabled tier reports zeros. */
void swap_stats(unsigned out[5]);

int swap_busy(void);
int swap_prefetch(unsigned handle);

struct swap_dma_stats {
    unsigned reads, writes, failures, waits;
};
extern struct swap_dma_stats swap_dma;
