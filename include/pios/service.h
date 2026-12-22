#pragma once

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
