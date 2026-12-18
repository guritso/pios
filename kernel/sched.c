#include <string.h>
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
            t->run();
        }
    }
    disk_scan_tick();
#ifdef __arm__
    if (!shutdown_pending)
        proc_run();
#endif
}
