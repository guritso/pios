#include "pios/bootctl.h"
#ifdef PIOS_PAN
#include "pan.h"
#include "pios/service.h"
#define PIOS_AUDIO_DRIVER
#include "pios/audio.h"
#include "pios/mic.h"
#define PIOS_VIDEO_DRIVER
#include "pios/video.h"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "syscode.h"
#include "pios.h"
#include "pios/crash.h"
#include "pios/storage.h"
#include "pios/sysconfig.h"
#include "pios/swap.h"
#include "pios/layout.h"
#include "pios/proc.h"
#include "drivers/power/vibrator.h"
#include "drivers/input/keylight.h"
#include "drivers/bluetooth/bluetooth.h"
#ifndef PIOS_PAN
#include "net/bluetooth/channel.h"
#endif
#include "crypto/monocypher.h"
#include "update.h"

#include "pios/charger.h"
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

#ifdef PIOS_NOR_BOOT
#include "boot/vita/board.h"
#include "boot/vita/splash.h"
#include "pios/pkg.h"

extern const unsigned char board_data[] __attribute__((aligned(4)));
extern const unsigned board_data_len;

/* Advance the secret before any consumer gets bytes. Never use a fixed
 * image key, wall clock or device identifier as SSH entropy. */
static int boot_secret(uint8_t secret[32])
{
    uint8_t *old=NULL, *check=NULL, expanded[64], blank[32]={0};
    unsigned n=0,m=0;
    int ok=0;
    fs_init();
    if(sd_health("rng")) goto out;
    const struct sysconfig *paths=sysconfig_read();
    if(!paths || store_load(paths->seed,&old,&n) || n!=32 ||
       !crypto_verify32(old,blank)) goto out;
    crypto_blake2b(expanded,sizeof expanded,old,n);
    if(store_write(paths->seed,expanded,32) || store_load(paths->seed,&check,&m) ||
       m!=32 || crypto_verify32(check,expanded)) goto out;
    memcpy(secret,expanded+32,32);
    ok=1;
out:
    if(old){crypto_wipe(old,n);free(old);}
    if(check){crypto_wipe(check,m);free(check);}
    crypto_wipe(expanded,sizeof expanded);
    return ok;
}

static void report_boot_timing(void)
{
    if((REG32(0x143b0000)&~3u)!=BOOT_MAGIC ||
       VITA_TIMING->magic!=VITA_TIMING_MAGIC || VITA_TIMING->version!=1)return;
    char msg[80];
    snprintf(msg,sizeof msg,"splash=%u ms rc=%d; probe=%u ms",
        VITA_TIMING->splash-VITA_TIMING->stage,(int)VITA_TIMING->splash_status,
        VITA_TIMING->probe-VITA_TIMING->splash);
    klog("boot","loader",msg);
    snprintf(msg,sizeof msg,"meta=%u sig=%u copy=%u hash=%u ms; tries=%u",
        VITA_TIMING->inspect-VITA_TIMING->probe,
        VITA_TIMING->auth_ms,VITA_TIMING->copy_ms,VITA_TIMING->hash_ms,VITA_TIMING->copies);
    klog("boot","loader",msg);
    snprintf(msg,sizeof msg,"stage to handoff %u ms (excludes ROM/cold init)",
        VITA_TIMING->handoff-VITA_TIMING->stage);
    klog("boot","loader",msg);
    VITA_TIMING->magic=0;
}
static void provision(void)
{
    char status[40];
    uint8_t secret[32];
    if (board_data_len!=sizeof(struct bt_packet) || memcmp(board_data,"VBT1",4))
        return;
    if(!boot_secret(secret)){
        klog("pan","boot.rng","unavailable");
        return;
    }
    bt_test((const struct bt_packet *)board_data,status);
    klog("bt","firmware",status);
    if(!strcmp(status,"BT 17.47.4")) ready=pan_start(secret);
    crypto_wipe(secret,32);
}
#else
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
                        output("Check Bluetooth login credentials");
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
#endif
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
#ifdef PIOS_NOR_DIAGNOSTIC
    extern void vita_probe(void);
    vita_probe();
#endif
    vita_ahb_init();
#endif
    sys_data.page_reset = 1;
    sys_start();
    vibrator_shutdown(); /* Turn off inherited motor before provisioning. */
    /* sys_start applies the loader's brightness. Use that same value for
       every subsequent query and keypad adjustment. */
    light = sys_data.brightness;
    console_boot_begin();
#ifdef PIOS_NOR_BOOT
    unsigned token = REG32(0x143b0000);
    console_boot_logo((token & ~1u) == (BOOT_MAGIC | 2u));
#endif
    console_boot_status(0, "Initialized", "display");
    printf("PiOS: LCD started, entering proc_init\n");
    fflush(stdout);
#ifdef PIOS_PAN
    audio_boot_pmu_init();
    if (platform==VITA_BOARD) {
        int trim=charger_trim_init(sys_data.chip_id);
        char code[20];
        snprintf(code,sizeof code,"%d",trim);
        klog("charger",trim>0 ? "factory trim" : "eFuse error",code);
#ifndef PIOS_NOR_BOOT
        printf("PiOS charger block3 trim=%d\n",trim);
        fflush(stdout);
#endif
    }
#endif
    proc_init();
#ifdef PIOS_NOR_BOOT
    report_boot_timing();
#endif
    console_boot_status(0, "Initialized", "processes");
#ifndef PIOS_NOR_BOOT
    printf("PiOS: proc_init returned, starting USB provisioning\n");
    fflush(stdout);
    refresh();
#else
    sd_update_boot();
#endif
    provision();
    console_boot_status(ready ? 0 : -1, ready ? "Provisioned" : "Provision", "BT");
    refresh(); /* Offer an actual startup frame; a busy LCD returns immediately. */
    fstab_boot();
    vibrator_init();
    keylight_init();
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
#ifdef PIOS_NOR_BOOT
    /* A missing card may disable networking. Local rescue must still boot. */
    int awaiting_health=1;
#else
    printf("PiOS USB done, BT=%d\n", ready);
    fflush(stdout);
#endif
    unsigned start = sys_timer_ms();
    while (!shutdown_pending) {
        unsigned elapsed=sys_timer_ms()-start;
        schedule(elapsed);
#ifdef PIOS_NOR_BOOT
        if(!shutdown_pending) {
            crash_mark(TRACE_LIVE,0);
            ab_live_tick();
            crash_tick(elapsed);
            kmsg_tick(elapsed);
        }
        /* Require the user-mode supervisor to have reached its event loop.
         * A stalled scheduler, failed spawn or dead service never confirms. */
        if(awaiting_health && elapsed>=3000 && !shutdown_pending &&
           supervisor_pid>0 && service_user_owner()==supervisor_pid &&
           service_user_ready()){
            awaiting_health=0;
            int rc=boot_health_ok();
            klog("boot","handoff",rc ? "failed" : "confirmed");
            if (!rc) { crash_init(); kmsg_init(elapsed); }
        }
#endif
    }
#ifdef PIOS_PAN
    video_shutdown();
    mic_shutdown();
    audio_shutdown();
#endif
    vibrator_shutdown();
    /* Finish SD programming and readback before releasing the rails. */
    while (swap_busy()) {}
#ifdef PIOS_NOR_BOOT
    kmsg_flush();
    crash_stop(shutdown_pending);
#endif
    start = sys_timer_ms();
    while (sys_timer_ms() - start < 250)
        radio();
    (void)tmp_umount();
    eject_sd();
#ifdef PIOS_NOR_BOOT
    if(shutdown_pending==2 && !boot_watchdog(2)) for(;;) {}
#endif
    board_off();
    return 0;
}
