/* Force-include only when compiling lwIP core/tcp_in.c. */
#include "lwip/inet_chksum.h"
u16_t pan_tcp_sum(struct pbuf *, u8_t, u16_t, const ip_addr_t *, const ip_addr_t *);
#define ip_chksum_pseudo pan_tcp_sum
