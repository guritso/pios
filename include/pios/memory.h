#pragma once
#include <stdint.h>
#include <stdlib.h>

enum mem_owner {
    MEM_OTHER, MEM_PROCESS, MEM_USER, MEM_TABLE, MEM_STACK, MEM_FS,
    MEM_SWAP, MEM_DISPLAY, MEM_TTY, MEM_NET, MEM_SSH, MEM_TLS, MEM_PKG, MEM_AUDIO, MEM_CAMERA, MEM_COUNT
};

uintptr_t page_alloc_for(enum mem_owner);
/* Pinned, contiguous physical pages for bounded DMA; preserve reserve and
 * reject runs crossing max_end. No eviction/compaction or partial allocation. */
uintptr_t page_alloc_run(enum mem_owner,unsigned pages,unsigned reserve,uintptr_t max_end);
int page_free_run(enum mem_owner,uintptr_t start,unsigned pages);

#ifdef __arm__
void *heap_tag(void *, unsigned);
void page_usage(unsigned *);
int memory_report(char *, unsigned);
#else
static inline void *heap_tag(void *p, unsigned owner) { (void)owner; return p; }
#endif

static inline void *kmalloc(enum mem_owner owner, size_t size)
{
    return heap_tag(malloc(size), owner);
}
static inline void *kcalloc(enum mem_owner owner, size_t n, size_t size)
{
    return heap_tag(calloc(n, size), owner);
}
static inline void *krealloc(enum mem_owner owner, void *ptr, size_t size)
{
    return heap_tag(realloc(ptr, size), owner);
}
