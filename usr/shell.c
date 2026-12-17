#include <stdio.h>
#include <string.h>
#include "pios.h"
#include "pios/storage.h"
#ifdef __arm__
#include "pios/proc.h"
#endif

__attribute__((noinline, used)) void shell(enum terminal tty, const char *input, char *out)
{
    char cmd[LINE];
    strcpy(out, "EINVAL");
    if (strlen(input) >= LINE)
        return;
    strcpy(cmd, input);
    char *arg = cmd;
    while (*arg && *arg != ' ')
        ++arg;
    if (*arg)
        *arg++ = 0;
#define IS(x) (!strcmp(cmd, x))
    if (IS("help"))
        strcpy(out, "tty clear dmesg ping [host] uname uptime free ps procs stop/start lcd|net "
                    "ls cd pwd mkdir touch cat write cp mv rm rmdir mount umount jobs echo run "
                    "light 1..100 net gsm get NAME shutdown df lsblk");
    else if (IS("df") || IS("lsblk")) {
        if (!*arg || (IS("df") && !strcmp(arg, "-h")))
            disk_report(out, IS("lsblk") ? 2 : !!*arg);
    } else if (IS("dmesg") || IS("logs"))
        log_read(arg, out);
    else if (IS("cat") && !strcmp(arg, "/proc/kmsg"))
        log_read("", out);
    else if (IS("clear"))
        strcpy(out, CLEAR_SCREEN);
    else if (IS("ping")) {
        if (!strcmp(arg, "status")) {
            strcpy(out, ping_result[tty]);
            return;
        }
        if (!online || tasks[TASK_NET].paused) {
            strcpy(out, "ENETDOWN");
            return;
        }
        if (*fetch) {
            strcpy(out, "EBUSY");
            return;
        }
        if (!*arg)
            arg = "gateway";
        if (*arg == '-' || strlen(arg) >= sizeof fetch - 5)
            return;
        for (const char *p = arg; *p; p++)
            if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
                  (*p >= '0' && *p <= '9') || *p == '.' || *p == '-'))
                return;
        strcpy(fetch, "ping:");
        strcpy(fetch + 5, arg);
        fetch_owner = tty;
        requested = uptime_ms;
        strcpy(ping_result[tty], "pending");
        strcpy(out, "queued: ping status");
    } else if (IS("tty"))
        strcpy(out, tty == TTY_LOCAL ? (platform == NATIVE_SIM ? "stdin" : "tty1") : "remote");
    else if (IS("uname") || (IS("cat") && !strcmp(arg, "/proc/version")))
        strcpy(out, platform == NATIVE_SIM    ? "PiOS 0.1 Linux host build"
                    : platform == UNICORN_ARM ? "PiOS 0.1 ARM926 Unicorn"
                                              : "PiOS 0.1 armv5te VITA IV SC6531E");
    else if (IS("uptime") || (IS("cat") && !strcmp(arg, "/proc/uptime")))
        sprintf(out, "%u ms", uptime_ms);
    else if (IS("free") || (IS("cat") && !strcmp(arg, "/proc/meminfo")))
        meminfo(out);
    else if (IS("ps") || (IS("cat") && !strcmp(arg, "/proc/tasks"))) {
        strcpy(out, "TID TASK STATE RUNS");
        for (int i = 0; i < TASK_COUNT; i++) {
            if (!tasks[i].runs && !tasks[i].paused)
                continue;
            sprintf(out + strlen(out), "\n%d %s %s %u", i + 1, tasks[i].name,
                    tasks[i].paused ? "stop" : "run", tasks[i].runs);
        }
    } else if (IS("procs")) {
#ifdef __arm__
        proc_list_text(out, MSG);
#else
        strcpy(out, "PID PPID STATE TTY TICKS NAME");
#endif
    } else if (IS("stop") || IS("start")) {
        for (int i = TASK_LCD; i <= TASK_NET; i++)
            if (!strcmp(tasks[i].name, arg)) {
                tasks[i].paused = IS("stop");
                klog("sched", cmd, tasks[i].name);
                strcpy(out, "OK");
            }
    } else if (IS("echo"))
        strcpy(out, arg);
    else if (IS("ls") || IS("cat") || IS("rm") || IS("write") || IS("touch") || IS("mkdir") ||
             IS("cp") || IS("mv") || IS("cd") || IS("pwd") || IS("rmdir") || IS("mount") ||
             IS("umount") || IS("jobs"))
        files(tty, cmd, arg, out);
    else if (IS("light")) {
        if (platform == NATIVE_SIM) {
            strcpy(out, "ENODEV");
            return;
        }
        unsigned n = 0;
        while (*arg) {
            if (*arg < '0' || *arg > '9')
                return;
            n = n * 10 + (*arg++ - '0');
            if (n > 100)
                return;
        }
        if (!n)
            return;
        brightness(light = n);
        strcpy(out, "OK");
    } else if (IS("net") || (IS("cat") && !strcmp(arg, "/proc/net")))
        sprintf(out, "%s %s\nauth rx %u tx %u\nrequest %s",
                platform == VITA_BOARD    ? "L2CAP"
                : platform == UNICORN_ARM ? "Unicorn bridge"
                                          : "host wire",
                online ? "connected" : "offline", auth_rx, auth_tx,
                tasks[TASK_NET].paused ? "paused"
                : *fetch               ? "pending"
                                       : "idle");
    else if (IS("get") || IS("gsm")) {
        if (IS("gsm") && !*arg)
            arg = "status";
        if (!online || tasks[TASK_NET].paused) {
            strcpy(out, "ENETDOWN");
            return;
        }
        if (*fetch) {
            strcpy(out, "EBUSY");
            return;
        }
        if (!*arg || strlen(arg) >= sizeof fetch - 4)
            return;
        for (char *p = arg; *p; p++)
            if ((*p < 'a' || *p > 'z') && (*p < '0' || *p > '9'))
                return;
        if (IS("gsm")) {
            strcpy(fetch, "gsm-");
            if (!strcmp(arg, "status"))
                strcpy(fetch, "gsmstatus");
            else
                strcpy(fetch + 4, arg);
        } else
            strcpy(fetch, arg);
        fetch_owner = tty;
        requested = uptime_ms;
        strcpy(out, "queued -> /tmp/http");
    } else if (IS("shutdown")) {
        if (copy_busy()) {
            strcpy(out, "EBUSY");
            return;
        }
        shutdown_pending = 1;
        strcpy(out, "power off");
    } else {
        klog(tty == TTY_LOCAL ? "sh.tty1" : "sh.pts0", "unknown command", "ENOENT");
        strcpy(out, "ENOENT: help");
    }
}

void shell_tab(char *line, char *choices)
{
    static const char *const names[] = {
        "cpu", "df", "lsblk", "cat",  "cd",     "clear", "cp",     "dmesg", "echo",     "free",  "get",  "gsm",
        "help", "jobs",   "light", "logs",   "ls",    "mkdir",    "mount", "mv",   "net",
        "ping", "procs",  "ps",     "pwd",   "rm",     "rmdir", "run", "shutdown", "start", "stop", "touch",
        "tty",  "umount", "uname", "uptime", "write", NULL};
    complete_local(line, choices, names);
}
