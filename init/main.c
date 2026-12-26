#ifdef PIOS_PAN
#include "pan.h"
#include "pios/service.h"
#define PIOS_AUDIO_DRIVER
#include "pios/audio.h"
#include "pios/mic.h"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "syscode.h"
#include "pios.h"
#include "pios/storage.h"
#include "pios/swap.h"
#include "pios/layout.h"
#include "pios/proc.h"
#include "drivers/power/vibrator.h"
#include "drivers/bluetooth/bluetooth.h"
#ifndef PIOS_PAN
#include "net/bluetooth/channel.h"
#endif
#include "crypto/monocypher.h"
#include "update.h"

static int ready;
__attribute__((used, noinline)) size_t app_mem_reserve(void *start, size_t size)
{
    uintptr_t p = (uintptr_t)start;
    if (p >= BT_RAM_BASE || p + size != 0x143fc000)
        return 0;
    uintptr_t pool = (p + 512u * 1024u + PAGE_SIZE - 1u) & ~(uintptr_t)(PAGE_SIZE - 1u);
    if (pool > BT_RAM_BASE)
        pool = BT_RAM_BASE;
    page_init(pool, BT_RAM_BASE);
    heap_base = p;
    heap_bytes = pool - p;
    return heap_bytes;
}

static int read_usb(void *f, uint8_t *buf, unsigned n) { return fread(buf, 1, n, f); }

static void provision(void)
{
    const unsigned size = sizeof(struct bt_packet) + 6 + 32;
    unsigned capacity = size;
#ifdef PIOS_PAN
    capacity += PAN_SETUP_BYTES;
#endif
    uint8_t *buf = malloc(capacity);
    if (!buf)
        return;
    FILE *f = fopen("live.bin", "rb");
    uint32_t len = 0;
    if (f) {
        int ok = update_receive(read_usb, f, buf, capacity, &len, NULL) == UPDATE_READY;
        fclose(f);
        if (ok && (len == size || len == capacity) && !memcmp(buf, "VBT1", 4)) {
            char status[40];
            bt_test((struct bt_packet *)buf, status);
            klog("bt", "firmware", status);
            if (!strcmp(status, "BT 17.47.4")) {
#ifdef PIOS_PAN
                if (len == size || pan_setup(buf + size))
                    ready = pan_start(buf + size - 32);
                else {
                    klog("pan", "provision", "SD setup failed");
                    output("PAN SD setup failed");
                }
#else
                if (!memcmp(buf + sizeof(struct bt_packet), (uint8_t[6]){0}, 6)) {
                    if (!remote_direct(buf + size - 32)) {
                        klog("bt", "provision", "key unavailable");
                        output("Check /etc/vita.key");
                        goto done;
                    }
                } else remote_init(buf + size - 32);
                channel_start(buf + sizeof(struct bt_packet));
                channel_probe();
                ready = 1;
#endif
            }
        }
    }
#ifndef PIOS_PAN
done:
#endif
    crypto_wipe(buf, capacity);
    free(buf);
}
#ifndef PIOS_PAN
void channel_request(const uint8_t *data, unsigned n) { remote_enqueue(data, n); }

__attribute__((noinline, used)) int remote_send(const uint8_t *data, unsigned n)
{
    return channel_send(data, n);
}
#endif
__attribute__((noinline, used)) void radio(void)
{
    if (ready) {
#ifdef PIOS_PAN
        pan_poll();
#else
        channel_poll();
        online = channel_ready();
#endif
    }
}
extern void board_off(void);

#ifdef PIOS_PAN
/* Match the stock SC6531E boot sequence at 0xb78. The individual
 * bit functions are undocumented; preserve the other AHB fields. */
__attribute__((noinline)) static void vita_ahb_init(void)
{
    volatile uint32_t *const b4 = (volatile uint32_t *)0x205000b4u;
    *b4 |= 0x30000000u;
}
#endif

int main(void)
{
    if (sys_data.chip_id != 0x65620001 || sys_data.display.w2 != WIDTH ||
        sys_data.display.h2 != HEIGHT)
        return 1;
#ifdef PIOS_PAN
    vita_ahb_init();
#endif
    sys_data.page_reset = 1;
    sys_start();
    vibrator_shutdown(); /* Turn off inherited motor before provisioning. */
    /* sys_start applies the loader's brightness. Use that same value for
       every subsequent query and keypad adjustment. */
    light = sys_data.brightness;
    console_boot_begin();
    console_boot_status(0, "Initialized", "display");
    printf("PiOS: LCD started, entering proc_init\n");
    fflush(stdout);
#ifdef PIOS_PAN
    audio_boot_pmu_init();
#endif
    proc_init();
    console_boot_status(0, "Initialized", "processes");
    printf("PiOS: proc_init returned, starting USB provisioning\n");
    fflush(stdout);
    refresh();
    provision();
    console_boot_status(ready ? 0 : -1, ready ? "Provisioned" : "Provision", "BT");
    refresh(); /* Offer an actual startup frame; a busy LCD returns immediately. */
    fstab_boot();
    vibrator_init();
#ifdef PIOS_PAN
    if (ready) {
        service_register(&bluetooth_service);
        service_register(&sshd_service);
        services_poll();
    }
    /* Service policy and restart supervision run in this detached user
     * process. The kernel never loads service definitions itself. */
    int supervisor_pid=proc_spawn_path("/bin/serviced",2,-2,0);
    console_boot_status(supervisor_pid>0?0:-1,"Spawned","service supervisor");
#endif
    klog("bt", "provision", ready ? "ready" : "unavailable");
    printf("PiOS USB done, BT=%d\n", ready);
    fflush(stdout);
    unsigned start = sys_timer_ms();
    while (!shutdown_pending)
        schedule(sys_timer_ms() - start);
#ifdef PIOS_PAN
    mic_shutdown();
    audio_shutdown();
#endif
    vibrator_shutdown();
    /* Finish SD programming and readback before releasing the rails. */
    while (swap_busy()) {}
    start = sys_timer_ms();
    while (sys_timer_ms() - start < 250)
        radio();
    (void)tmp_umount();
    eject_sd();
    board_off();
    return 0;
}
