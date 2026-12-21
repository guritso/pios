#pragma once
/* CM4 PAN profile, not the PiOS PAN defaults. */
#define NO_SYS 1
#define LWIP_SOCKET 0
#define LWIP_NETCONN 0
#define LWIP_DHCP 1
#define LWIP_DNS 1
#define LWIP_UDP 1
#define LWIP_RAW 0
#define LWIP_IPV6 0
#define LWIP_SINGLE_NETIF 1
#define LWIP_STATS 0
#define IP_REASSEMBLY 0
#define IP_FRAG 0
#define MEM_ALIGNMENT 4
#define MEM_SIZE 8192
#define TCP_MSS 256
#define TCP_WND (4 * TCP_MSS)
#define TCP_SND_BUF (4 * TCP_MSS)
#define TCP_SND_QUEUELEN 16
#define TCP_QUEUE_OOSEQ 0
#define MEMP_NUM_TCP_PCB 7
#define MEMP_NUM_TCP_PCB_LISTEN 1
#define MEMP_NUM_TCP_SEG 18
#define PBUF_POOL_SIZE 4
#define PBUF_POOL_BUFSIZE 320
#define LWIP_TIMEVAL_PRIVATE 1
#define LWIP_NOASSERT 1
#define SYS_LIGHTWEIGHT_PROT 0

#define LWIP_ARP 1
#define LWIP_ETHERNET 1
#define LWIP_ICMP 1
#define MEMP_NUM_UDP_PCB 7

#define DNS_TABLE_SIZE 3
#define DNS_MAX_REQUESTS 3
#define DNS_MAX_NAME_LENGTH 96
#define DNS_MAX_SERVERS 1
#define DNS_MAX_SOURCE_PORTS 2
#define DNS_PORT_ALLOWED(p) ((p)>=44000 && (p)<48000)
#define ARP_TABLE_SIZE 3
#define LWIP_ACD 1
#define LWIP_DHCP_DOES_ACD_CHECK 1

/* Preserve the first burst while resolving the gateway MAC. */
#define ARP_QUEUEING 1
#define ARP_QUEUE_LEN 4
#define MEMP_NUM_ARP_QUEUE 8
