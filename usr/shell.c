#include <stdio.h>
#include <string.h>
#include "pios.h"
#include "pios/net.h"
#include "pios/battery.h"
#include "pios/charger.h"
#include "pios/bin.h"
#include "pios/storage.h"
#ifndef __arm__
#include "applet_help.h"
/* Portable simulator only. All commands on ARM enter /bin/sh in user mode. */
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
    int short_help = !IS("ls") && !IS("df");
    int info = !strcmp(arg, "--help") || (short_help && !strcmp(arg, "-h"));
    int version = !strcmp(arg, "--version") || !strcmp(arg, "-V");
    if (info || version) {
        const char *doc = IS("help") ? "help [OFFSET]\nList commands." :
                          IS("cd") ? "cd DIR\nChange directory." :
                          IS("pkg") ? "pkg list\n  pkg install NAME\n  pkg update NAME\n  pkg query [NAME]\n  pkg remove NAME" : NULL;
        for (unsigned i = 0; !doc && i < APP_COUNT; ++i)
            if (IS(names[i])) doc = usage[i];
        if (doc) {
            if (version) snprintf(out, MSG, "%s 1.0.0", cmd);
            else snprintf(out, MSG, "Usage\n  %s\n\n  %s--help\n  -V, --version",
                          doc, short_help ? "-h, " : "");
            return;
        }
    }
    if (IS("help")) {
        unsigned pos = 0;
        out[0] = 0;
        if (*arg) {
            for (; *arg; arg++) {
                if (*arg < '0' || *arg > '9' || pos > 1000) {
                    strcpy(out, "EINVAL"); return;
                }
                pos = pos * 10 + (unsigned)(*arg - '0');
            }
        }
        if (!pos) strcpy(out, "cd exit help run");
        const char *name;
        for (; (name = bin_name(pos)); pos++) {
            if (strlen(out) + strlen(name) + 20 >= MSG) {
                sprintf(out + strlen(out), "\n[offset %u]", pos);
                break;
            }
            if (*out) strcat(out, " ");
            strcat(out, name);
        }
    }
    else if (IS("df") || IS("lsblk")) {
        if (!*arg || (IS("df") && !strcmp(arg, "-h")))
            disk_report(out, IS("lsblk") ? 2 : !!*arg);
    } else if (IS("dmesg") || IS("logs"))
        log_read(arg, out);
    else if (IS("cat") && !strcmp(arg, "/proc/kmsg"))
        log_read("", out);
    else if (IS("clear"))
        strcpy(out, CLEAR_SCREEN);
    else if (IS("pkg")) {
        char *name = strchr(arg, ' ');
        if (name) *name++ = 0; else name = arg + strlen(arg);
        unsigned op;
        if (!strcmp(arg, "query") || !strcmp(arg, "-Q") || !strcmp(arg, "remove") || !strcmp(arg, "-R")) {
            int rc = bin_manage(!strcmp(arg, "remove") || !strcmp(arg, "-R"), name, out);
            if (rc) strcpy(out, errno_text(rc));
            return;
        }
        if (!strcmp(arg, "list") || !strcmp(arg, "-Sl")) op = NET_OP_PKG_LIST;
        else if (!strcmp(arg, "install")) op = NET_OP_PKG_INSTALL;
        else if (!strcmp(arg, "update")) op = NET_OP_PKG_UPDATE;
        else if (!strcmp(arg, "status")) op = NET_OP_RESULT;
        else if (!strcmp(arg, "cancel")) op = NET_OP_CANCEL;
        else { strcpy(out, "Use pkg --help"); return; }
        int rc = net_call((int)tty + 1, tty == TTY_LOCAL, op, name, out);
        if (rc) strcpy(out, errno_text(rc));
    }
    else if (IS("ping") || IS("get") || IS("gsm") || IS("net")) {
        unsigned op;
        if (IS("ping")) op = !strcmp(arg, "status") ? NET_OP_PING_STATUS : NET_OP_PING;
        else if (IS("get")) op = NET_OP_GET;
        else if (IS("gsm")) op = NET_OP_GSM;
        else if (!*arg) op = NET_OP_INFO;
        else if (!strncmp(arg, "result ", 7)) { op = NET_OP_RESULT; arg += 7; }
        else if (!strncmp(arg, "cancel ", 7)) { op = NET_OP_CANCEL; arg += 7; }
        else if (!strncmp(arg, "speedtest ", 10)) { op = NET_OP_SPEEDTEST; arg += 10; }
        else return;
        int rc = net_call((int)tty + 1, tty == TTY_LOCAL, op, arg, out);
        if (rc) strcpy(out, errno_text(rc));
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
    else if (IS("cat") && !strcmp(arg, "/proc/charger"))
        charger_snapshot(out,CHARGER_TEXT_CAP);
    else if ((IS("battery") && (!*arg || !strcmp(arg, "status"))) ||
             (IS("cat") && !strcmp(arg, "/proc/battery")))
        battery_snapshot(out);
    else if (IS("ps") || (IS("cat") && !strcmp(arg, "/proc/tasks"))) {
        strcpy(out, "TID TASK STATE RUNS");
        for (int i = 0; i < TASK_COUNT; i++) {
            if (!tasks[i].runs && !tasks[i].paused)
                continue;
            sprintf(out + strlen(out), "\n%d %s %s %u", i + 1, tasks[i].name,
                    tasks[i].paused ? "stop" : "run", tasks[i].runs);
        }
    } else if (IS("procs"))
        strcpy(out, "PID PPID STATE TTY TICKS NAME");
    else if (IS("stop") || IS("start")) {
        for (int i = TASK_LCD; i <= TASK_NET; i++)
            if (!strcmp(tasks[i].name, arg)) {
                tasks[i].paused = IS("stop");
                if (i == TASK_NET && tasks[i].paused) net_offline();
                klog("sched", cmd, tasks[i].name);
                if (tty != TTY_LOCAL) strcpy(out, "OK");
                else *out = 0;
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
    } else if (IS("cat") && !strcmp(arg, "/proc/net")) {
        net_info(out);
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

#endif

void shell_tab_tty(int tty, char *line, char *choices)
{
    static const char *const builtins[] = {"cd", "exit", "help", "run", "export", "unset", ".", NULL};
    complete_tty(tty, line, choices, builtins);
}

void shell_tab(char *line, char *choices)
{
    shell_tab_tty(TTY_LOCAL, line, choices);
}
