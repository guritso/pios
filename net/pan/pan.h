#pragma once
#include <stdint.h>
void pan_seed(const uint8_t *);
int pan_start(const uint8_t *);
void pan_poll(void);
void pan_info(char *);
int pan_read(const char *, void *, unsigned);
int ssh_start(void);
void ssh_poll(int up);
void ip_requests(int up);
