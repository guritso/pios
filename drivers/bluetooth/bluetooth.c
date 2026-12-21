#include <stdio.h>
#include <string.h>
#include "syscode.h"
#include "bluetooth.h"

void clean_invalidate_dcache(void);

#define REG(address) (*(volatile uint32_t *)(uintptr_t)(address))
#define CTRL(offset) REG(0x8b000000u + (offset))

#ifdef PIOS_PAN
#include "crypto/monocypher.h"
/* Only patch the verified controller in RAM, before releasing reset.
 * The loader sends the original packet even for a CM4-enabled kernel. */
static int cm4_load(const struct bt_packet *packet, uint8_t *iram, uint8_t *psram)
{
    static const uint8_t iram_digest[32]={0x0a,0x3c,0x1f,0x46,0x79,0x39,0x9b,0xdb,0x8e,0x14,0xd7,0x23,0xc9,0xab,0xd1,0x27,0x4b,0xe8,0x48,0x31,0xdb,0x0f,0x89,0x4e,0xc3,0x35,0xf2,0xc0,0x0d,0xb8,0x50,0x11};
    static const uint8_t psram_digest[32]={0xa4,0xb4,0x08,0x2a,0x33,0x23,0x71,0xe8,0xd9,0x97,0xbb,0x08,0x91,0x11,0x08,0x22,0x74,0x08,0x21,0xbc,0xdc,0xc1,0xa6,0x4d,0x1b,0x1b,0xdf,0xed,0x91,0xbf,0xaf,0x7b};
    static const uint8_t rx[]={
#include "rx.inc"
    };
    static const uint8_t publish[]={
#include "publish.inc"
    };
    static const uint8_t worker[]={
#include "worker.inc"
    };
    static const uint8_t call[]={1,0xf0,0x17,0xfc};
    uint8_t digest[32];
    _Static_assert(sizeof rx==80 && sizeof publish==54, "controller hooks");
    _Static_assert(sizeof worker<=0xc000 && BT_RAM_BASE+BT_RAM_SIZE==0x143b0000u,"CM4 window");
    crypto_blake2b(digest,32,(const uint8_t *)packet->iram,BT_IRAM_SIZE);
    if (memcmp(digest,iram_digest,32)) return 0;
    crypto_blake2b(digest,32,(const uint8_t *)packet->code,BT_CODE_SIZE);
    if (memcmp(digest,psram_digest,32)) return 0;
    memcpy(iram+0xe4,rx,sizeof rx);
    *(uint32_t *)(iram+0xa04)=0x1003c0c1;
    memcpy(psram+0xb4ba,call,sizeof call);
    memcpy(psram+0xccce,publish+2,sizeof publish-2);
    memcpy(psram+0x3c000,worker,sizeof worker);
    clean_invalidate_dcache();
    return !memcmp(iram+0xe4,rx,sizeof rx) && *(uint32_t *)(iram+0xa04)==0x1003c0c1 &&
           !memcmp(psram+0xb4ba,call,sizeof call) && !memcmp(psram+0xccce,publish+2,sizeof publish-2) &&
           !memcmp(psram+0x3c000,worker,sizeof worker);
}
#endif
static int power_up(void)
{
    // Stock Thumb routine 0x2f6b2, with a bounded power-state wait.
    CTRL(0x1068) = 1u << 26;
    CTRL(0x274) &= ~(1u << 25);
    CTRL(0x22c) &= ~(1u << 18);
    CTRL(0x22c) &= ~(1u << 16);
    uint32_t start = sys_timer_ms();
    while ((CTRL(0x278) >> 10) & 31)
        if (sys_timer_ms() - start >= 100)
            return 0;
    return 1;
}

void bt_test(const struct bt_packet *packet, char *status)
{
    uintptr_t sp;
    __asm__ volatile ("mov %0, sp" : "=r"(sp));
    if (sp < 0x143b0000 || sp >= 0x143c0000 ||
        packet->iram[0] != 0x47d8 || packet->iram[1] != 0x1000b109) {
        strcpy(status, "BT layout error");
        return;
    }
    printf("BT start SP=%x power=%x\n", (unsigned)sp, (unsigned)CTRL(0x278));
    fflush(stdout);
    if (!power_up()) {
        strcpy(status, "BT power timeout");
        return;
    }
    CTRL(0x10a8) = 1u << 29;
    CTRL(0x280) |= 0x8001c;
    void *iram = (void *)0x40002800;
    void *psram = (void *)BT_RAM_BASE;
    memset(iram, 0, 0x5800);
    memset(psram, 0, BT_RAM_SIZE);
    memcpy(iram, packet->iram, BT_IRAM_SIZE);
    memcpy(psram, packet->code, BT_CODE_SIZE);
    clean_invalidate_dcache();
    if (memcmp(iram, packet->iram, BT_IRAM_SIZE) ||
        memcmp(psram, packet->code, BT_CODE_SIZE)) {
        strcpy(status, "BT RAM error");
        return;
    }

    // Stock 0x37f10 maps PSRAM relative to the start of external RAM.
    CTRL(0x10a8) = 1u << 15;
#ifdef PIOS_PAN
    if (!cm4_load(packet,iram,psram)) {
        strcpy(status,"CM4 firmware mismatch");
        return;
    }
#endif
    CTRL(0x2a0) = 1;
    CTRL(0x2a8) = BT_RAM_BASE - 0x14000000u;
    CTRL(0x2b0) = BT_RAM_SIZE;
    if (CTRL(0x2a8)!=BT_RAM_BASE-0x14000000u || CTRL(0x2b0)!=BT_RAM_SIZE) {
        strcpy(status,"BT window mismatch");
        return;
    }
    memcpy(psram, packet->config, BT_CONFIG_SIZE);
    clean_invalidate_dcache();
    volatile uint8_t *shared = (volatile uint8_t *)0x30100000;
    shared[0x320] = 0;
    for (unsigned i = 0; i < 8; i++)
        shared[0x322 + i] = 0;
    printf("BT mapped base=%x size=%x\n", (unsigned)CTRL(0x2a8), (unsigned)CTRL(0x2b0));
    fflush(stdout);

    CTRL(0x280) &= ~0x8001cu;
    CTRL(0x10a8) = 1;
    CTRL(0x1068) = 1u << 26;
    CTRL(0x2068) = 1u << 26;
    uint32_t start = sys_timer_ms();
    while (shared[0x320] != 1) {
        if (sys_timer_ms() - start >= 2000) {
            CTRL(0x1068) = 1u << 26;
            strcpy(status, "BT timeout");
            return;
        }
    }
    char version[9] = {0};
    for (unsigned i = 0; i < 8; ++i) {
        uint8_t byte = shared[0x322 + i];
        if (!byte)
            break;
        version[i] = byte >= 32 && byte < 127 ? byte : '?';
    }
#ifdef PIOS_PAN
    shared[0x328] = 0;
    *(volatile uint32_t *)(shared + 0x324) = 0;
    shared[0x320] = 0;
    shared[0x329] = 0;
    /* Arm only after controller initialization and before HCI startup. */
    REG(0x3010051c) = 0x89abcdefu;
    REG(0x301005e0) = 0x76543210u;
    REG(0x30100520) = 0;
    REG(0x30100580) = 0;
    REG(0x30100524) = 0x31435052u;
#else
    shared[0x320] = 0;
#endif
    sprintf(status, "BT %s", version);
    printf("BT ready after %u ms\n", (unsigned)(sys_timer_ms() - start));
}
