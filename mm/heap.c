#include <string.h>
#include <stdio.h>
#include "pios.h"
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
static int heap_scan(unsigned *free_bytes, unsigned *largest)
{
    const uintptr_t header = 2 * sizeof(uintptr_t);
    if (!heap_base || heap_bytes < 4 * header || heap_bytes > 4 * 1024 * 1024 ||
        heap_base > UINTPTR_MAX - heap_bytes || (heap_base | heap_bytes) % sizeof(uintptr_t))
        return 0;
    uintptr_t end = heap_base + heap_bytes - header;
    uintptr_t prev = 0, cur = heap_base;
    unsigned available = 0, biggest = 0;
    for (unsigned count = 0; count < heap_bytes / header; count++) {
        uintptr_t words[2];
        memcpy(words, (void *)cur, header);
        if (words[0] != prev)
            return 0;
        if (cur == end) {
            if (words[1] != 0 - sizeof(void *))
                return 0;
            *free_bytes = available;
            if (largest) *largest = biggest;
            return 1;
        }
        if (cur == heap_base && words[1] != 0 - header)
            return 0;
        int used = (intptr_t)words[1] < 0;
        uintptr_t len = used ? 0 - words[1] : words[1];
        if (len < header || len % sizeof(uintptr_t) || len > end - cur)
            return 0;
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
    if (!heap_scan(&available, &largest)) return 0;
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
    if (!heap_scan(&available, NULL))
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
    if (!heap_scan(&available, &largest)) {
        strcpy(out, "heap unavailable");
        return;
    }
    unsigned pages = page_total_count();
    sprintf(out, "%s heap %u B\nfree %u B", platform == UNICORN_ARM ? "Unicorn" : "VITA",
            heap_bytes, available);
    if (pages)
        sprintf(out + strlen(out), "\npages %u/%u", page_free_count(), pages);
    snprintf(out + strlen(out), MSG - strlen(out),
             "\nlargest %u B\nheap failures %u\nlast failed %u B",
             largest, heap_failures, heap_last_request);
#endif
}
