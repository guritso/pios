#include "pios/battery.h"
#include <string.h>
#include <stdio.h>
#ifndef PIOS_PAN
#include "net/bluetooth/channel.h"
#endif
#include "pios/storage.h"
#include "drivers/power/vibrator.h"
#include "pios.h"
#include "pios/crash.h"
#include "pios/net.h"
#ifdef __arm__
#define PIOS_SIM_DRIVER
#include "pios/sim.h"
#endif
#ifdef PIOS_PAN
#include "pios/service.h"
#define PIOS_AUDIO_DRIVER
#include "pios/audio.h"
#include "pios/mic.h"
#define PIOS_VIDEO_DRIVER
#include "pios/video.h"
#include "pan.h"
#endif

#ifdef __arm__
volatile unsigned platform = VITA_BOARD;
#else
volatile unsigned platform = NATIVE_SIM;
#endif
unsigned uptime_ms, light = 55;
int online, shutdown_pending;
struct task tasks[] = {
    {"bt", radio, 0, 0, 0, 0},        {"tty1", keyboard, 5, 0, 0, 0},
    {"lcd", refresh, 40, 0, 0, 0},    {"net", net_tick, 100, 0, 0, 0},
#ifndef PIOS_PAN
    {"remoted", remoted, 0, 0, 0, 0},
#endif
    {"copy", copy_tick, 1, 0, 0, 0},
};

/* Measure wall time, including kernel and device waits. Emit at most
 * one warning per second per task, without formatting on the fast path. */
#ifdef __arm__
extern uint32_t sys_timer_ms(void);
static uint32_t task_clock(void)
{
    return platform == VITA_BOARD ? sys_timer_ms() : 0;
}

unsigned lcd_busy_ms, user_dispatch_ms;
static void task_elapsed(unsigned id, unsigned start)
{
    static unsigned last[TASK_COUNT + 2];
    unsigned end = task_clock(), elapsed = end - start;
    if (!elapsed) return;
    if (id == TASK_LCD) lcd_busy_ms += elapsed;
    if (id == TASK_COUNT + 1) user_dispatch_ms += elapsed;
    const char *name = id < TASK_COUNT ? tasks[id].name : id == TASK_COUNT ? "disk" : "proc";
#ifndef PIOS_PAN
    channel_work(name, elapsed);
#endif
    if (elapsed < 50 || (last[id] && end - last[id] < 1000)) return;
    last[id] = end;
    char status[32];
    snprintf(status, sizeof status, "%u ms", elapsed);
    klog("slow", name, status);
}
#endif

__attribute__((noinline, used)) void schedule(unsigned now)
{
    static int started, link;
    uptime_ms = now;
    vibrator_tick();
    if (!started) {
        klog("kernel", "scheduler", "ready");
        console_boot_status(0, "Started", "scheduler");
        started = 1;
        console_boot_end();
    }
    if (online != link) {
        if (!online) {
            net_offline();
#ifdef __arm__
            tty_sessions_reset();
#endif
        }
        link = online;
        klog(platform == VITA_BOARD ? "bt" : "bridge", "link", link ? "up" : "down");
    }
    for (unsigned i = 0; i < TASK_COUNT; ++i) {
        struct task *t = &tasks[i];
        if ((platform != VITA_BOARD && i == TASK_BT) ||
            (platform == NATIVE_SIM && (i == TASK_TTY || i == TASK_LCD)))
            continue;
        if (!t->paused && (int32_t)(now - t->next) >= 0) {
            t->next = now + t->period;
            t->runs++;
#ifdef __arm__
            unsigned start = task_clock();
#endif
            crash_mark(i,0);
            t->run();
#ifdef __arm__
            task_elapsed(i, start);
#endif
        }
    }
#ifdef __arm__
    unsigned start = task_clock();
#endif
#ifdef PIOS_PAN
    crash_mark(TRACE_DISK,0);
    audio_poll();
    mic_poll();
    video_poll();
    services_poll();
#endif
    #ifdef __arm__
    sim_poll();
    if (!shutdown_pending) battery_tick();
    #endif
    disk_scan_tick();
#if defined(PIOS_PAN) && defined(__arm__)
    if (platform == VITA_BOARD && online && !tasks[TASK_BT].paused)
        pan_service_pending();
#endif
#ifdef __arm__
    task_elapsed(TASK_COUNT, start);
    if (!shutdown_pending) {
        start = task_clock();
        crash_mark(TRACE_PROC,0);
        proc_run();
        task_elapsed(TASK_COUNT + 1, start);
    }
#endif
}

/* Short, nonblocking driver top halves only. Safe in long PIO loops
 * and in the masked timer trap, never dispatch a task from here. */
void board_io_checkpoint(void)
{
#ifdef PIOS_PAN
    if (platform == VITA_BOARD && online && !tasks[TASK_BT].paused)
        pan_rx_capture();
#endif
}
