#pragma once
#include <stdint.h>
struct ssh_config {
    unsigned port, password, pubkey, max_tries;
    char authorized[128];
};
int ssh_config_load(struct ssh_config *);
int ssh_authorized(const char *path, const char *algorithm, const char *encoded);
unsigned ssh_listener_port(void);
