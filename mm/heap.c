#include <string.h>
#include <stdio.h>
#include "pios.h"
#include "pios/memory.h"
#include "../vendor/fpdoom/fpdoom/libc/chunk.h"
#include "pios/layout.h"
#include "pios/proc.h"
#ifndef __arm__
#include <malloc.h>
#endif

unsigned heap_bytes;
uintptr_t heap_base;

#ifdef __arm__
/* FPDoom malloc: positive chunk lengths are free, negative are occupied.
 * Do not trust heap links as addresses. Traverse by checked length only. */
static int heap_scan(unsigned *free_bytes, unsigned *largest, unsigned *usage)
{
    const uintptr_t header = sizeof(struct _mchunk);
    if (!heap_base || heap_bytes < 4 * header || heap_bytes > 4 * 1024 * 1024 ||
        heap_base > UINTPTR_MAX - heap_bytes || (heap_base | heap_bytes) % sizeof(uintptr_t))
        return 0;
    uintptr_t end = heap_base + heap_bytes - header;
    uintptr_t prev = 0, cur = heap_base;
    unsigned available = 0, biggest = 0;
    for (unsigned count = 0; count < heap_bytes / header; count++) {
        struct _mchunk chunk;
        memcpy(&chunk, (void *)cur, header);
        if ((uintptr_t)chunk.prev != prev)
            return 0;
        if (cur == end) {
            if ((uintptr_t)chunk.size != 0 - sizeof(void *))
                return 0;
            *free_bytes = available;
            if (largest) *largest = biggest;
            return 1;
        }
        if (cur == heap_base && (uintptr_t)chunk.size != 0 - header)
            return 0;
        int used = chunk.size < 0;
        uintptr_t len = used ? 0 - (uintptr_t)chunk.size : (uintptr_t)chunk.size;
        if (len < header || len % sizeof(uintptr_t) || len > end - cur)
            return 0;
        if (usage && used && cur != heap_base) {
            if (chunk.owner >= MEM_COUNT) return 0;
            usage[chunk.owner] += len;
        }
        if (!used) {
            available += len - header;
            if (len - header > biggest) biggest = len - header;
        }
        prev = cur;
        cur += len;
    }
    return 0;
}
#endif

/* Advisory preflight only. Allocation itself can still fail. */
int heap_can_alloc(unsigned bytes)
{
#ifdef __arm__
    unsigned available, largest;
    if (!heap_scan(&available, &largest, NULL)) return 0;
    unsigned align = sizeof(uintptr_t);
    if (bytes < 2u * align) bytes = 2u * align;
    if (bytes > UINT32_MAX - align + 1u) return 0;
    return largest >= ((bytes + align - 1u) & ~(align - 1u));
#else
    (void)bytes;
    return 1;
#endif
}

int ram_usage_bytes(unsigned *used, unsigned *total)
{
#ifdef __arm__
    unsigned available;
    if (!heap_scan(&available, NULL, NULL))
        return 0;
    unsigned pages = page_total_count(), free = page_free_count();
    if (free > pages)
        return 0;
    /* The sparse /tmp fallback uses this page pool, not a fixed arena. */
    *total = heap_bytes + pages * PAGE_SIZE;
    *used = heap_bytes - available + (pages - free) * PAGE_SIZE;
    return 1;
#else
    (void)used;
    (void)total;
    return 0;
#endif
}

void meminfo(char *out)
{
#ifndef __arm__
    struct mallinfo2 m = mallinfo2();
    sprintf(out, "Linux process heap\nused %zu B\nfree %zu B", m.uordblks, m.fordblks);
#else
    extern unsigned heap_failures, heap_last_request;
    unsigned available, largest;
    if (!heap_scan(&available, &largest, NULL)) {
        strcpy(out, "heap unavailable");
        return;
    }
    unsigned pages = page_total_count();
    sprintf(out, "%s heap %u B\nfree %u B", platform == UNICORN_ARM ? "Unicorn" : "VITA",
            heap_bytes, available);
    if (pages)
        sprintf(out + strlen(out), "\npages %u/%u", page_free_count(), pages);
    snprintf(out + strlen(out), MSG - strlen(out),
             "\nlargest %u B\nheap failures %u\nlast failed %u B\noom kills %u",
             largest, heap_failures, heap_last_request, oom_kills);
#endif
}

#ifdef __arm__
__attribute__((noinline)) int memory_report(char *out, unsigned cap)
{
    static const char *const names[MEM_COUNT] = {
        "other", "process", "user", "pagetable", "kstack", "fs", "swap",
        "display", "tty", "net", "ssh", "tls", "pkg", "audio", "camera"
    };
    unsigned heap[MEM_COUNT] = {0}, pages[MEM_COUNT] = {0}, available;
    if (!heap_scan(&available, NULL, heap)) return -EIO_;
    page_usage(pages);
    unsigned meta = heap_bytes - available;
    int used = snprintf(out, cap, "owner heap_B pages_B\n");
    for (unsigned i = 0; i < MEM_COUNT; ++i) {
        if (used < 0 || (unsigned)used >= cap) return -EIO_;
        meta -= heap[i];
        int n = snprintf(out + used, cap - used, "%s %u %u\n", names[i], heap[i], pages[i]);
        if (n < 0) return -EIO_;
        used += n;
    }
    if ((unsigned)used >= cap) return -EIO_;
    int n = snprintf(out + used, cap - used, "metadata %u 0\n", meta);
    return n < 0 || (unsigned)(used + n) >= cap ? -EIO_ : used + n;
}
#endif
