#pragma once
#include "pios/proc.h"

/* Cooperative services. Only the scheduler executes lifecycle callbacks. */
enum service_state { SERVICE_OFF, SERVICE_STARTING, SERVICE_ON, SERVICE_STOPPING };
struct service {
    const char *name;
    enum service_state (*state)(void);
    int (*power)(int on);
    void (*detail)(char *);
    void (*poll)(int);
    unsigned request, since;
    int failed, boot_start;
    struct service *next;
};

extern struct service bluetooth_service, sshd_service;
/* SYS_SERVICE takes the ordinal in argument 1 for this read-only operation. */
#define SERVICE_LIST_ENTRY 5u
void service_register(struct service *s);
void services_poll(void);
int service_list_at(unsigned ordinal, char *out);
int service_request(const char *name, unsigned op, char *out);

/* The user-mode supervisor owns executable policy and child lifetimes.
 * The kernel transports lifecycle requests and stores status only. */
enum { SERVICE_USER_CLAIM=6, SERVICE_USER_PUBLISH, SERVICE_USER_NEXT,
       SERVICE_USER_WAIT, SERVICE_USER_QUEUE, SERVICE_USER_RELOAD };
enum { SERVICE_USER_FAILED=4, SERVICE_USER_BACKOFF };
struct service_unit_info { char name[PROC_NAME]; int pid, status; unsigned state; };
struct service_unit_request { char name[PROC_NAME]; unsigned action; };
int service_name_valid(const char *name);
int service_is_builtin(const char *name);
int service_user_claim(int pid);
int service_user_owner(void);
#ifdef PIOS_NOR_BOOT
int service_user_ready(void);
#endif
void service_user_release(int pid);
void service_user_reset(void);
int service_user_publish(int pid, const struct service_unit_info *info);
int service_user_next(int pid, struct service_unit_request *req);
int service_user_pending(void);
int service_user_queue(const struct service_unit_request *req, int create, char *out);
int service_user_reload(void);
