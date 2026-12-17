#include <string.h>
#include <stdio.h>
#include "pios.h"
#include "pios/proc.h"
#ifndef __arm__
#include <malloc.h>
#endif

unsigned heap_bytes;
uintptr_t heap_base;

/* FPDoom malloc: positive chunk lengths are free, negative are occupied.
 * Do not trust heap links as addresses. Traverse by checked length only. */
void meminfo(char *out)
{
#ifndef __arm__
    struct mallinfo2 m = mallinfo2();
    sprintf(out, "Linux process heap\nused %zu B\nfree %zu B", m.uordblks, m.fordblks);
    return;
#endif
    const uintptr_t header = 2 * sizeof(uintptr_t);
    strcpy(out, "heap unavailable");
    if (!heap_base || heap_bytes < 4 * header || heap_bytes > 4 * 1024 * 1024 ||
        heap_base > UINTPTR_MAX - heap_bytes || (heap_base | heap_bytes) % sizeof(uintptr_t))
        return;
    uintptr_t end = heap_base + heap_bytes - header;
    uintptr_t prev = 0, cur = heap_base;
    unsigned available = 0;
    for (unsigned count = 0; count < 1024; count++) {
        uintptr_t words[2];
        memcpy(words, (void *)cur, header);
        if (words[0] != prev)
            return;
        if (cur == end) {
            if (words[1] == 0 - sizeof(void *)) {
                unsigned pages = page_total_count();
                if (pages)
                    sprintf(out, "%s heap %u B\nfree %u B\npages %u/%u",
                            platform == UNICORN_ARM ? "Unicorn" : "VITA", heap_bytes,
                            available, page_free_count(), pages);
                else
                    sprintf(out, "%s heap %u B\nfree %u B",
                            platform == UNICORN_ARM ? "Unicorn" : "VITA", heap_bytes,
                            available);
            }
            return;
        }
        if (cur == heap_base && words[1] != 0 - header)
            return;
        int used = (intptr_t)words[1] < 0;
        uintptr_t len = used ? 0 - words[1] : words[1];
        if (len < header || len % sizeof(uintptr_t) || len > end - cur)
            return;
        if (!used)
            available += len - header;
        prev = cur;
        cur += len;
    }
}
