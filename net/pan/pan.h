#pragma once
#include <stdint.h>
void pan_seed(const uint8_t *);
int pan_start(const uint8_t *);
void pan_poll(void);
void pan_rx_capture(void);
int pan_rx_pending(void);
void pan_service_pending(void);
void pan_info(char *);
void ip_requests(int up);
enum { PAN_SETUP_BYTES = 4 + 6 + 48 + 121 };
int pan_setup(const uint8_t *);
int pan_control(unsigned op, unsigned index, char *out);
