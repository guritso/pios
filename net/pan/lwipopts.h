#pragma once
#define NO_SYS 1
#define LWIP_SOCKET 0
#define LWIP_NETCONN 0
#define LWIP_DHCP 1
#define LWIP_DNS 1
#define LWIP_IPV6 0
#define LWIP_SINGLE_NETIF 1
#define LWIP_NETIF_STATUS_CALLBACK 1
#define LWIP_NETIF_LINK_CALLBACK 1
#define LWIP_NETIF_TX_SINGLE_PBUF 1
#define LWIP_TIMERS 1
#define LWIP_STATS 1
#define LWIP_RAW 1
#define MEMP_NUM_RAW_PCB 7
#define IP_REASSEMBLY 0
#define IP_FRAG 0
#define MEM_ALIGNMENT 4
#define MEM_SIZE 32768
#define TCP_MSS 1460
/* Maximum TCP receive window without window scaling. */
#define TCP_WND 65535
#define TCP_SND_BUF (4*TCP_MSS)
#define TCP_SND_QUEUELEN 32
#define TCP_OOSEQ_MAX_PBUFS 8
#define MEMP_NUM_UDP_PCB 6
#define MEMP_NUM_TCP_PCB 12
#define LWIP_TCP_KEEPALIVE 1
#define SO_REUSE 1
#define PBUF_POOL_SIZE 48 /* Back the larger receive window. */
#define PBUF_POOL_BUFSIZE 1536
#define MEMP_NUM_TCP_SEG 64
#define LWIP_TIMEVAL_PRIVATE 1
#define LWIP_NOASSERT 1
#define LWIP_TCPIP_CORE_LOCKING 0
#define SYS_LIGHTWEIGHT_PROT 0
