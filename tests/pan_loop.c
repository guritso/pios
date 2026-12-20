/* Replace only the Bluetooth NIC with emulated Ethernet in the test build. */
#include "lwip/dhcp.h"
#include "lwip/etharp.h"
#include "lwip/init.h"
#include "lwip/timeouts.h"
#include "netif/ethernet.h"
#include "pan.h"
#include "pios/service.h"
#include "pios/net.h"
#include "pios/bin.h"
#include "pan_repo.h"
#include "pios.h"
#include <string.h>
static struct netif nic;
static struct pbuf *frames[16];
static unsigned head, count;
static err_t send_frame(struct netif *iface, struct pbuf *p)
{
    (void)iface;
    if (count == 16)
        return ERR_MEM;
    struct pbuf *copy = pbuf_clone(PBUF_RAW, PBUF_RAM, p);
    if (!copy)
        return ERR_MEM;
    frames[(head + count++) % 16] = copy;
    return ERR_OK;
}
static err_t setup(struct netif *iface)
{
    iface->name[0] = 'b';
    iface->name[1] = 't';
    iface->mtu = 1500;
    iface->hwaddr_len = 6;
    memcpy(iface->hwaddr, "\x02PiOS1", 6);
    iface->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_LINK_UP;
    iface->output = etharp_output;
    iface->linkoutput = send_frame;
    return ERR_OK;
}
#define ENTRY __attribute__((used, noinline))
ENTRY int loop_start(const uint8_t *seed)
{
    pan_seed(seed);
    if (!pan_setup(seed+32) || !pan_setup(seed+32)) return -3;
    lwip_init();
    if (!netif_add_noaddr(&nic, NULL, setup, ethernet_input))
        return -1;
    netif_set_default(&nic);
    netif_set_up(&nic);
    service_register(&sshd_service);
    services_poll();
    if (sshd_service.state() != SERVICE_ON)
        return -2;
    return dhcp_start(&nic);
}
ENTRY int loop_io(uint8_t *buf, unsigned n)
{
    if (n) {
        struct pbuf *p = pbuf_alloc(PBUF_RAW, n, PBUF_RAM);
        if (!p)
            return -1;
        pbuf_take(p, buf, n);
        if (ethernet_input(p, &nic))
            pbuf_free(p);
    }
    sys_check_timeouts();
    online = dhcp_supplied_address(&nic);
    ip_requests(online);
    pan_repo_tick(online);
    if (!count)
        return 0;
    struct pbuf *p = frames[head];
    head = (head + 1) % 16;
    count--;
    n = pbuf_copy_partial(p, buf, 1600, 0);
    pbuf_free(p);
    return n;
}

/* Drive the package queue from the virtual NIC test without a live SSH login. */
ENTRY __attribute__((retain)) int loop_package(unsigned op, const char *arg, char *out)
{
    return net_call(5000, 0, op, arg, out);
}
ENTRY __attribute__((retain)) uintptr_t loop_package_lookup(void)
{
    return (uintptr_t)bin_lookup("/bin/hello");
}
