#pragma once
#include <stdint.h>
void pan_seed(const uint8_t *);
int pan_start(const uint8_t *);
struct netif;
int pan_lease_up(struct netif *nic);
void pan_poll(void);
int pan_mail_irq(void);
void pan_rx_capture(void);
int pan_rx_pending(void);
void pan_service_pending(void);
void pan_info(char *);
void ip_requests(int up);
enum { PAN_SETUP_BYTES = 4 + 6 + 48 + 121 };
int pan_setup(const uint8_t *);
int pan_control(unsigned op, unsigned index, char *out);
extern unsigned echo_diff;
int echo_start(unsigned now, unsigned seq, unsigned tag_value);
int echo_poll(unsigned now, unsigned *header);
void echo_cancel(void);

int pan_socket(unsigned, unsigned *);
void pan_socket_drop(unsigned);
