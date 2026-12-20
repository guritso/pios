#pragma once
#include "pios.h"
#include "pios/proc.h"

#define TTY_JOB_PREFIX "\036queued "
#define TTY_JOB_DONE "done\n"
#define TTY_JOB_PENDING "pending"
#define TTY_JOB_BYTES "pending\n\036hex "
#define TTY_JOB_LOG "pending\n\036log "
#define TTY_JOB_PROGRESS TTY_JOB_PENDING "\n"
int net_call(int pid, int notify_local, unsigned op, const char *arg, char *out);
void net_poll(char *out, int packages);
void net_complete(const char *packet, char *reply, int packages);
void net_tick(void);
void net_offline(void);
void net_drop(int pid);
int net_ticket_pending(const char *ticket);
void net_info(char *out);
void net_touch(const char *ticket);
void net_speed_progress(const char *ticket, unsigned done, unsigned total, unsigned elapsed_ms);
void net_foreground_status(int pid, const char *id, char *out);
void net_next(char *out);
unsigned net_package_size(uint32_t id);
void net_fragment(uint32_t id, unsigned offset, const uint8_t *data, unsigned len, char *out);

void net_pkg_connect(uint32_t id, const char *url);
void net_pkg_bytes(uint32_t id, unsigned done, unsigned total);
