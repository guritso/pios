#include "pan.h"
#include "bnep_lwip.h"
#include "btstack_event.h"
#include "btstack_memory.h"
#include "btstack_run_loop_embedded.h"
#include "classic/bnep.h"
#include "classic/btstack_link_key_db_memory.h"
#include "crypto/monocypher.h"
#include "drivers/bluetooth/mailbox.h"
#include "hci.h"
#include "l2cap.h"
#include "lwip/dhcp.h"
#include "lwip/init.h"
#include "pios.h"
#include "pios/storage.h"
#include "syscode.h"
#include <stdio.h>
#include <string.h>

static bd_addr_t nap;
static uint8_t seed[32];
static uint64_t counter;
void pan_seed(const uint8_t *secret) { memcpy(seed, secret, sizeof seed); }
static int working, connected, connecting, ssh_ready;
static unsigned retry;
static const char *state = "off";
static void status(const char *s)
{
    state = s;
    klog("pan", "state", s);
}
uint32_t hal_time_ms(void) { return sys_timer_ms(); }
uint32_t sys_now(void) { return platform == VITA_BOARD ? sys_timer_ms() : uptime_ms; }
/* The cooperative loop is the sole owner. The timer IRQ never runs BTstack. */
void hal_cpu_disable_irqs(void) {}
void hal_cpu_enable_irqs(void) {}
void hal_cpu_enable_irqs_and_sleep(void) {}

int pan_entropy(unsigned char *dst, unsigned n)
{
    static const uint8_t nonce[8] = {0};
    counter = crypto_chacha20_djb(dst, NULL, n, seed, nonce, counter);
    return 0;
}
uint32_t pan_random(void)
{
    uint32_t v;
    pan_entropy((void *)&v, sizeof v);
    return v;
}
int pan_read(const char *path, void *buf, unsigned cap)
{
    FIL f;
    UINT n = 0;
    if (f_open(&f, path, FA_READ))
        return 0;
    unsigned len = f_size(&f);
    int ok = len && len <= cap && !f_read(&f, buf, len, &n) && n == len;
    return f_close(&f) || !ok ? 0 : (int)n;
}

static void (*receive_packet)(uint8_t, uint8_t *, uint16_t);
static void register_rx(void (*cb)(uint8_t, uint8_t *, uint16_t)) { receive_packet = cb; }
static int noop(void) { return 0; }
static int busy;
static unsigned sent;
static int available(uint8_t type)
{
    (void)type;
    return !busy;
}
static int send_packet(uint8_t type, uint8_t *data, int n)
{
    uint8_t frame[500];
    if (busy || n < 0 || n > 499)
        return -1;
    frame[0] = type;
    memcpy(frame + 1, data, n);
    bt_transmit(frame, n + 1);
    busy = 1;
    sent = sys_now();
    return 0;
}
static const hci_transport_t transport = {.name = "SC6531E",
                                          .open = noop,
                                          .close = noop,
                                          .register_packet_handler = register_rx,
                                          .can_send_packet_now = available,
                                          .send_packet = send_packet};

static void mailbox(void)
{
    static uint8_t frame[1700 + HCI_INCOMING_PRE_BUFFER_SIZE];
    static unsigned used, need;
    unsigned n = bt_receive_begin();
    for (unsigned i = 0; i < n; i++) {
        uint8_t c = bt_receive_byte(i);
        uint8_t *p = frame + HCI_INCOMING_PRE_BUFFER_SIZE;
        if (!used && c != 2 && c != 4)
            continue;
        if (used < 1700)
            p[used] = c;
        used++;
        if (used == 3 && p[0] == 4)
            need = 3 + c;
        if (used == 5 && p[0] == 2)
            need = 5 + p[3] + 256u * c;
        if (need != used)
            continue;
        /* Limit outgoing ACL fragments to the physical mailbox. */
        if (need == 14 && p[0] == 4 && p[1] == 14 && p[4] == 5 && p[5] == 16 && !p[6] &&
            (p[8] || p[7] > 240)) {
            p[7] = 240;
            p[8] = 0;
        }
        if (need <= 1700)
            receive_packet(p[0], p + 1, need - 1);
        used = need = 0;
    }
    if (n)
        bt_receive_end();
    if (busy && (bt_tx_free() || sys_now() - sent >= 15)) {
        uint8_t done[] = {HCI_EVENT_TRANSPORT_PACKET_SENT, 0};
        busy = 0;
        receive_packet(HCI_EVENT_PACKET, done, sizeof done);
    }
}

/* Store just the configured NAP bond, never a key for an unsolicited peer. */
static void save_bond(void)
{
    uint8_t record[23], old[23];
    link_key_type_t type;
    if (!gap_get_link_key_for_bd_addr(nap, record + 7, &type))
        return;
    memcpy(record, nap, 6);
    record[6] = type;
    const char *path = "1:/etc/nap.key";
    if (pan_read(path, old, sizeof old) != sizeof old || memcmp(old, record, sizeof old)) {
        FIL file;
        UINT n = 0;
        int ok = 0;
        if (!f_open(&file, path, FA_CREATE_ALWAYS | FA_WRITE)) {
            ok = !f_write(&file, record, sizeof record, &n) && n == sizeof record;
            if (f_close(&file))
                ok = 0;
        }
        klog("pan", "bond", ok ? "saved" : "SD write failed");
    }
    crypto_wipe(record, sizeof record);
    crypto_wipe(old, sizeof old);
}
static void event(uint8_t type, uint16_t cid, uint8_t *p, uint16_t len)
{
    (void)cid;
    (void)len;
    if (type != HCI_EVENT_PACKET)
        return;
    struct netif *nic = bnep_lwip_get_interface();
    switch (p[0]) {
    case BTSTACK_EVENT_STATE:
        working = btstack_event_state_get_state(p) == HCI_STATE_WORKING;
        if (working)
            status("ready");
        break;
    case BNEP_EVENT_CHANNEL_OPENED:
        connecting = 0;
        if (!bnep_event_channel_opened_get_status(p)) {
            connected = 1;
            save_bond();
            status(dhcp_start(nic) == ERR_OK ? "DHCP" : "DHCP failed");
            break;
        }
        status("NAP refused");
        retry = sys_now() + 10000;
        break;
    case BNEP_EVENT_CHANNEL_CLOSED:
        dhcp_stop(nic);
        netif_set_addr(nic, IP4_ADDR_ANY4, IP4_ADDR_ANY4, IP4_ADDR_ANY4);
        connected = connecting = 0;
        retry = sys_now() + 5000;
        status("disconnected");
        break;
    }
}
static btstack_packet_callback_registration_t registration;
int pan_start(const uint8_t *secret)
{
    fs_init();
    if (pan_read("1:/etc/nap.mac", nap, 6) != 6) {
        status("missing nap.mac");
        return 0;
    }
    pan_seed(secret);
    btstack_memory_init();
    btstack_run_loop_init(btstack_run_loop_embedded_get_instance());
    hci_init(&transport, NULL);
    hci_set_link_key_db(btstack_link_key_db_memory_instance());
    uint8_t record[23];
    if (pan_read("1:/etc/nap.key", record, sizeof record) == sizeof record &&
        !memcmp(record, nap, 6) && record[6] <= 8)
        gap_store_link_key_for_bd_addr(nap, record + 7, (link_key_type_t)record[6]);
    crypto_wipe(record, sizeof record);
    registration.callback = event;
    hci_add_event_handler(&registration);
    gap_ssp_set_io_capability(SSP_IO_CAPABILITY_NO_INPUT_NO_OUTPUT);
    gap_set_security_level(LEVEL_2);
    l2cap_init();
    lwip_init();
    bnep_init();
    bnep_lwip_init();
    bnep_lwip_get_interface()->mtu = 1500;
    netif_set_addr(bnep_lwip_get_interface(), IP4_ADDR_ANY4, IP4_ADDR_ANY4, IP4_ADDR_ANY4);
    bnep_lwip_register_packet_handler(event);
    ssh_ready = ssh_start();
    status("power up");
    return hci_power_control(HCI_POWER_ON) == 0;
}

void pan_poll(void)
{
    mailbox();
    btstack_run_loop_embedded_execute_once();
    if (working && !connected && !connecting && (int32_t)(sys_now() - retry) >= 0) {
        retry = sys_now() + 10000;
        status("connecting NAP");
        connecting = bnep_lwip_connect(nap, 0x000f, 0x1115, 0x1116) == 0;
    }
    int up = connected && dhcp_supplied_address(bnep_lwip_get_interface());
    if (up != online)
        status(up ? "lease acquired" : "no lease");
    online = up;
    if (ssh_ready)
        ssh_poll(up);
    ip_requests(up);
}
void pan_info(char *out)
{
    if (!online)
        snprintf(out, MSG, "PAN %s", state);
    else {
        struct netif *nic = netif_default;
        char ip[16], gw[16];
        ip4addr_ntoa_r(netif_ip4_addr(nic), ip, sizeof ip);
        ip4addr_ntoa_r(netif_ip4_gw(nic), gw, sizeof gw);
        snprintf(out, MSG, "PAN %s\nGW %s\nSSH %s", ip, gw, ssh_ready ? "port 22" : "off");
    }
}

extern void board_off(void);
void abort(void)
{
    klog("pan", "fatal", "controller initialization");
    board_off();
    for (;;) {
    }
}

/* USB first boot. Never truncate existing card files. */
static int ensure_dir(const char *path)
{
    FILINFO info;
    FRESULT rc = f_stat(path, &info);
    if (rc == FR_NO_FILE) return f_mkdir(path) == FR_OK;
    return rc == FR_OK && (info.fattrib & AM_DIR);
}

static int ensure_file(const char *path, const uint8_t *data, unsigned size)
{
    FIL file;
    FILINFO info;
    FRESULT rc = f_stat(path, &info);
    if (rc == FR_OK) {
        uint8_t saved[121];
        int match = pan_read(path, saved, size) == (int)size && !memcmp(saved, data, size);
        crypto_wipe(saved, sizeof saved);
        return match;
    }
    if (rc != FR_NO_FILE || f_open(&file, path, FA_CREATE_NEW | FA_WRITE)) return 0;
    UINT n = 0;
    int ok = f_write(&file, data, size, &n) == FR_OK && n == size;
    if (f_close(&file) || !ok) {
        f_unlink(path);
        return 0;
    }
    return 1;
}

int pan_setup(const uint8_t *data)
{
    fs_init();
    if (memcmp(data, "PAN1", 4) || sd_swap_health() ||
        !ensure_dir("1:/etc") || !ensure_dir("1:/root") ||
        !ensure_file("1:/etc/nap.mac", data + 4, 6) ||
        !ensure_file("1:/etc/host.der", data + 58, 121) ||
        !ensure_file("1:/etc/ssh.pwd", data + 10, 48)) {
        klog("pan", "SD setup", "check card or existing credentials");
        return 0;
    }
    klog("pan", "SD setup", "ready");
    return 1;
}
