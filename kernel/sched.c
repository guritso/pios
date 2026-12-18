#include <string.h>
#include <stdio.h>
#include "net/bluetooth/channel.h"
#include "pios/storage.h"
#include "pios.h"
#include "pios/net.h"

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
    {"remoted", remoted, 0, 0, 0, 0}, {"copy", copy_tick, 1, 0, 0, 0},
};

/* Measure wall time, including kernel and device waits. Emit at most
 * one warning per second per task, without formatting on the fast path. */
#ifdef __arm__
extern uint32_t sys_timer_ms(void);
static uint32_t task_clock(void)
{
    return platform == VITA_BOARD ? sys_timer_ms() : 0;
}

static void task_elapsed(unsigned id, unsigned start)
{
    static unsigned last[TASK_COUNT + 2];
    unsigned end = task_clock(), elapsed = end - start;
    if (!elapsed) return;
    const char *name = id < TASK_COUNT ? tasks[id].name : id == TASK_COUNT ? "disk" : "proc";
    channel_work(name, elapsed);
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
    if (!started) {
        klog("kernel", "scheduler", "ready");
        started = 1;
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
            t->run();
#ifdef __arm__
            task_elapsed(i, start);
#endif
        }
    }
#ifdef __arm__
    unsigned start = task_clock();
#endif
    disk_scan_tick();
#ifdef __arm__
    task_elapsed(TASK_COUNT, start);
    if (!shutdown_pending) {
        start = task_clock();
        proc_run();
        task_elapsed(TASK_COUNT + 1, start);
    }
#endif
}
