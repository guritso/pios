#include "pios/memory.h"
#include <string.h>
#include "pios.h"
#include "pios/layout.h"
#include "pios/proc.h"
#include "syscode.h"

#define MEM4(addr) (*(volatile uint32_t *)(uintptr_t)(addr))

enum {
    L1_SECTION = 0x12u,
    L1_COARSE = 0x11u,
    L1_AP_SVC = 1u << 10,
    L1_AP_MASK = 3u << 10,
    L1_CB = 3u << 2,
    L2_SMALL = 0x02u,
    L2_CB = 3u << 2,
    L2_AP_SVC = 0x550u,
    L2_AP_USR_RO = 0xaa0u,
    L2_AP_USR_RW = 0xff0u,
};

extern const uint8_t pios_vectors[], pios_vectors_end[];
void arch_enter_svc_mode(void);
uint32_t arch_read_ttb(void);
void arch_write_ttb(uint32_t);
void arch_write_dacr(uint32_t);
uint32_t arch_read_sctlr(void);
void arch_write_sctlr(uint32_t);
void arch_mmu_flush(void);

static uint32_t *kernel_ttb;

void arch_trap_init(void)
{
    arch_enter_svc_mode();
}

void mmu_init(void)
{
    uint32_t *ttb = (uint32_t *)(uintptr_t)(arch_read_ttb() & ~0x3fffu);
    if (!ttb) {
        ttb = (uint32_t *)0x143fc000u;
        memset(ttb, 0, 16384);
        for (unsigned i = 0x100; i < 0x110; ++i)
            ttb[i] = (i << 20) | L1_AP_SVC | L1_CB | L1_SECTION;
        for (unsigned i = 0x140; i < 0x144; ++i)
            ttb[i] = (i << 20) | L1_AP_SVC | L1_CB | L1_SECTION;
        for (unsigned i = 0x200; i < 0x900; ++i)
            ttb[i] = (i << 20) | L1_AP_SVC | L1_SECTION;
        uintptr_t vec_pa = page_alloc();
        uintptr_t vec_l2 = page_alloc_for(MEM_TABLE);
        if (vec_pa && vec_l2) {
            ((uint32_t *)vec_l2)[0xf0] = (uint32_t)vec_pa | L2_AP_SVC | L2_CB | L2_SMALL;
            ttb[0xfff] = (uint32_t)vec_l2 | L1_COARSE;
        }
        arch_write_ttb((uint32_t)(uintptr_t)ttb);
        arch_write_dacr(0x55u);
        arch_write_sctlr((arch_read_sctlr() & ~0x100u) | 0x3205u);
    } else {
        for (unsigned i = 0x040; i < 0x901; ++i) {
            if ((ttb[i] & 3u) == 2u)
                ttb[i] = (ttb[i] & ~L1_AP_MASK) | L1_AP_SVC;
        }
        for (unsigned i = 0; i < USER_SPAN >> 20; ++i)
            ttb[(USER_BASE >> 20) + i] = 0;
        /* Allow SVC writes to the high vector page before copying vectors. */
        MEM4(CHIPRAM_ADDR + 0x197c0u) = (CHIPRAM_ADDR + 0x19000u) | L2_AP_SVC | L2_CB | L2_SMALL;
        arch_mmu_flush();
        arch_write_dacr(0x55u);
    }
    kernel_ttb = ttb;
    memcpy((void *)0xffff0000u, pios_vectors, (size_t)(pios_vectors_end - pios_vectors));
    arch_mmu_flush();
}

uintptr_t mmu_l2_alloc(void)
{
    return page_alloc_for(MEM_TABLE);
}

void mmu_l2_free(uintptr_t l2)
{
    if (l2)
        page_free(l2);
}

int mmu_map_user(uintptr_t l2, uint32_t va, uintptr_t pa, int writeable)
{
    if (!l2 || va < USER_BASE || va >= USER_BASE + USER_SPAN || (va & (PAGE_SIZE - 1u)))
        return -1;
    uint32_t *entries = (uint32_t *)l2;
    entries[(va - USER_BASE) >> 12] =
        (uint32_t)pa | (writeable ? L2_AP_USR_RW : L2_AP_USR_RO) | L2_CB | L2_SMALL;
    return 0;
}

void mmu_unmap_user(uintptr_t l2, uint32_t va)
{
    ((uint32_t *)l2)[(va - USER_BASE) >> 12] = 0;
    arch_mmu_flush();
}

void mmu_switch_user(uintptr_t l2)
{
    if (!kernel_ttb)
        return;
    /* A 4 KiB L2 page contains four 1 KiB coarse translation tables. */
    for (unsigned i = 0; i < USER_SPAN >> 20; ++i)
        kernel_ttb[(USER_BASE >> 20) + i] = l2 ? ((uint32_t)(l2 + i * 1024u) | L1_COARSE) : 0u;
    arch_mmu_flush();
}

void arch_timer_init(void)
{
    if (platform == VITA_BOARD) {
        MEM4(0x8b0010a8u) |= 0x410000u;
        MEM4(0x8b001068u) = 0x2000u;
        sys_wait_us(50);
        MEM4(0x8b002068u) = 0x2000u;
        sys_wait_us(50);
    }
    MEM4(0x80000008u) |= 1u << 4;
    MEM4(0x81000008u) = 0;
#ifdef PIOS_PAN
    /* Check for a pending controller mailbox every ~250 us (32 kHz clock).
     * The scheduler independently enforces the normal user time budget. */
    MEM4(0x81000000u) = 8u;
#else
    MEM4(0x81000000u) = 131u;
#endif
    MEM4(0x8100000cu) = 1u;
    /* Timer0 crosses into the RTC clock domain. Start once instead of
     * repeatedly toggling LOAD/ENABLE at the speed of the CPU. */
    MEM4(0x81000008u) = 0xc0u;
}

int arch_timer_ack(void)
{
    if (!(MEM4(0x8100000cu) & 4u))
        return 0;
    MEM4(0x8100000cu) = 9u;
    return 1;
}
