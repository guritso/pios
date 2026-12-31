#include <string.h>
#include "pios/layout.h"
#include "pios/memory.h"
#include "pios/proc.h"

enum { MAX_PHYS_PAGES = 1024 };

static uintptr_t pool_base;
static unsigned pool_total, pool_free;
static uint8_t owners[MAX_PHYS_PAGES];
static uint8_t bitmap[MAX_PHYS_PAGES / 8];

void page_init(uintptr_t start, uintptr_t end)
{
    uintptr_t aligned = (start + PAGE_SIZE - 1) & ~(uintptr_t)(PAGE_SIZE - 1);
    uintptr_t limit = end & ~(uintptr_t)(PAGE_SIZE - 1);
    memset(bitmap, 0, sizeof bitmap);
    pool_base = aligned;
    if (limit <= aligned) {
        pool_total = pool_free = 0;
        return;
    }
    unsigned count = (unsigned)((limit - aligned) / PAGE_SIZE);
    if (count > MAX_PHYS_PAGES)
        count = MAX_PHYS_PAGES;
    pool_total = pool_free = count;
}

__attribute__((noinline, used)) uintptr_t page_alloc(void)
{
    return page_alloc_for(MEM_OTHER);
}

uintptr_t page_alloc_for(enum mem_owner owner)
{
    for (unsigned i = 0; i < pool_total; ++i) {
        if (!(bitmap[i >> 3] & (1u << (i & 7)))) {
            bitmap[i >> 3] |= (uint8_t)(1u << (i & 7));
            owners[i] = owner;
            --pool_free;
            uintptr_t pa = pool_base + (uintptr_t)i * PAGE_SIZE;
            memset((void *)pa, 0, PAGE_SIZE);
            return pa;
        }
    }
    return 0;
}

void page_free(uintptr_t pa)
{
    if (pa < pool_base || (pa - pool_base) % PAGE_SIZE)
        return;
    unsigned idx = (unsigned)((pa - pool_base) / PAGE_SIZE);
    if (idx >= pool_total)
        return;
    if (bitmap[idx >> 3] & (1u << (idx & 7))) {
        bitmap[idx >> 3] &= (uint8_t)~(1u << (idx & 7));
        ++pool_free;
    }
}

unsigned page_free_count(void) { return pool_free; }
unsigned page_total_count(void) { return pool_total; }

void page_usage(unsigned *bytes)
{
    for (unsigned i = 0; i < pool_total; ++i)
        if (bitmap[i >> 3] & (1u << (i & 7))) bytes[owners[i]] += PAGE_SIZE;
}

uintptr_t page_alloc_run(enum mem_owner owner,unsigned pages,unsigned reserve,uintptr_t max_end)
{
    if((unsigned)owner>=MEM_COUNT||!pages||pages>pool_free||pool_free-pages<reserve)return 0;
    unsigned run=0;
    for(unsigned i=0;i<pool_total;i++){
        uintptr_t end=pool_base+(uintptr_t)(i+1u)*PAGE_SIZE;
        if(end>max_end)break;
        if(bitmap[i>>3]&(1u<<(i&7)))run=0;
        else if(++run==pages){
            unsigned first=i+1u-pages;
            for(unsigned j=first;j<=i;j++){
                bitmap[j>>3]|=(uint8_t)(1u<<(j&7)); owners[j]=owner;
            }
            pool_free-=pages;
            uintptr_t pa=pool_base+(uintptr_t)first*PAGE_SIZE;
            memset((void *)pa,0,(size_t)pages*PAGE_SIZE);
            return pa;
        }
    }
    return 0;
}
int page_free_run(enum mem_owner owner,uintptr_t start,unsigned pages)
{
    if(!pages||start<pool_base||(start-pool_base)%PAGE_SIZE)return -1;
    unsigned first=(unsigned)((start-pool_base)/PAGE_SIZE);
    if(first>=pool_total||pages>pool_total-first)return -1;
    for(unsigned i=first;i<first+pages;i++)
        if(!(bitmap[i>>3]&(1u<<(i&7)))||owners[i]!=owner)return -1;
    memset((void *)start,0,(size_t)pages*PAGE_SIZE);
    for(unsigned i=first;i<first+pages;i++)bitmap[i>>3]&=(uint8_t)~(1u<<(i&7));
    pool_free+=pages;
    return 0;
}
