#pragma once
#include <stdint.h>
#define MSG 208
#define LINE 112
struct task {
    const char *name;
    void (*run)(void);
    unsigned period, next, runs;
    int paused;
};
enum {
    TASK_BT, TASK_TTY, TASK_LCD, TASK_NET,
#ifndef PIOS_PAN
    TASK_REMOTE,
#endif
    TASK_COPY, TASK_COUNT
};
#include "pios/tty.h"
extern struct task tasks[TASK_COUNT];
extern unsigned uptime_ms, light, heap_bytes;
extern uintptr_t heap_base;
void meminfo(char *);
int ram_usage_bytes(unsigned *used, unsigned *total);
int sync_wall(const char *);
void klog(const char *, const char *, const char *);
void console_boot_begin(void);
void console_boot_logo(int trial);
int console_boot_active(void);
int console_boot_initializing(void);
void console_boot_handoff(void);
void console_boot_end(void);
/* Actual lifecycle result: zero completed, positive pending, negative failed. */
void console_boot_status(int result, const char *action, const char *name);
/* Complete an operation which was actually queued during startup. */
void console_boot_result(int result, const char *action, const char *name);
#ifdef PIOS_NOR_BOOT
extern unsigned kernel_release;
#endif
void log_read(const char *, char *);
void log_read_skip(unsigned, char *);
enum platform { VITA_BOARD, UNICORN_ARM, NATIVE_SIM };
extern volatile unsigned platform;
#ifndef PIOS_PAN
extern unsigned auth_rx, auth_tx;
#endif
extern int online, shutdown_pending;
#define CLEAR_SCREEN "\033[2J\033[H"
void schedule(unsigned);
void keyboard(void);
void radio(void);
void refresh(void);
int display_irq(void);
void output(const char *);
void console_boot_header(const char *source);
void console_boot_row(const char *s, int result, unsigned marked);
void console_boot_clear(void);
void brightness(unsigned);
void shell(enum terminal, const char *, char *);
#ifdef __arm__
void shell_service(int, const char *, char *);
static inline void shell_submit(enum terminal tty, const char *in, char *out)
{
    shell_service((int)tty, in, out);
}
#else
#define shell_submit shell
#endif
void files(enum terminal, const char *, char *, char *);
#ifndef PIOS_PAN
int remote_direct(const uint8_t *);
int direct_login(void);
void remote_init(const uint8_t *);
void remote_enqueue(const uint8_t *, unsigned);
void remoted(void);
int remote_send(const uint8_t *, unsigned);
#endif
void complete_local(char *, char *, const char *const *);
void shell_tab(char *, char *);
void complete_tty(int, char *, char *, const char *const *);
void shell_tab_tty(int, char *, char *);

void board_io_checkpoint(void);
extern unsigned lcd_busy_ms, user_dispatch_ms;
