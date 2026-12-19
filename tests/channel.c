/* Exercise the real H4 state machine with a scripted controller mailbox. */
#include <assert.h>
#include <string.h>
#include "drivers/bluetooth/mailbox.h"

static uint32_t now;
static unsigned sent, tx_count, requests, rx_size;
static uint8_t tx[256];
static const uint8_t *rx;
static const uint8_t peer[] = {1,2,3,4,5,6};
uint32_t sys_timer_ms(void) { return now; }

static void capture(const uint8_t *data, unsigned size)
{
    assert(size >= 4 && size <= sizeof tx);
    memcpy(tx, data, size);
    sent = data[0] == 1 ? data[1] | data[2] << 8 : 0;
    ++tx_count;
}
static int tx_free = 1;
#define bt_tx_free() tx_free
#define bt_transmit capture
#define bt_receive_begin() rx_size
#define bt_receive_byte(i) rx[i]
#define bt_receive_end() (rx_size = 0)
#include "net/bluetooth/channel.c"

void channel_request(const uint8_t *data, unsigned length)
{
    assert(length == 1 && data[0] == 0x42);
    ++requests;
}
void klog(const char *a, const char *b, const char *c) { (void)a; (void)b; (void)c; }

static void reset(void)
{
    memset(&link, 0, sizeof link);
    memset(&discover, 0, sizeof discover);
    memset(&tagged_tx, 0, sizeof tagged_tx);
    link_polls = 0;
    now = 100;
    sent = tx_count = requests = rx_size = 0;
}

static void tick(uint32_t ms)
{
    now += ms;
    channel_poll();
}

static void inject(const uint8_t *data, unsigned size)
{
    rx = data;
    rx_size = size;
    channel_poll();
    assert(!rx_size);
}

static void disconnect(unsigned handle, uint8_t status, uint8_t reason)
{
    uint8_t msg[] = {4,5,4,status,0,0,reason};
    put16(msg + 4, handle);
    inject(msg, sizeof msg);
}

static void command_status(unsigned op, uint8_t status)
{
    uint8_t msg[] = {4,0x0f,4,status,1,0,0};
    put16(msg + 5, op);
    inject(msg, sizeof msg);
}

static void signal_acl(const uint8_t *data, unsigned size)
{
    uint8_t msg[9 + LINK_MTU] = {2,0,0,0,0,0,0,1,0};
    assert(size <= LINK_MTU);
    put16(msg + 1, 0x2000 | link.handle);
    put16(msg + 3, size + 4);
    put16(msg + 5, size);
    memcpy(msg + 9, data, size);
    inject(msg, 9 + size);
}

static void online_as(unsigned handle)
{
    channel_start(peer);
    link.have_handle = 1;
    link.handle = handle;
    link.remote = 0x41;
    link.sent = now;
    transition(ONLINE);
}

static void check_page(unsigned attempts)
{
    assert(sent == 0x405 && link.state == PAGING);
    assert(!memcmp(tx + 4, peer, sizeof peer));
    assert(channel_bt_status().attempts == attempts);
}

static void watchdog(void)
{
    reset();
    now = UINT32_MAX - 10000;
    online_as(7);
    tick(0);
    tick(19999);
    assert(channel_ready());
    assert(channel_bt_status().rx_idle_ms == 0);
    assert(channel_bt_status().max_poll_gap_ms == 19999);
    tick(1);
    assert(sent == 0x406 && !channel_ready());
    disconnect(7, 0, 0x13);
    assert(channel_bt_status().last_disconnect == 0x13);
    tick(PAGE_RETRY_MS);
    check_page(1);
}

static void peer_close(void)
{
    reset();
    online_as(7);
    const uint8_t stop[] = {6,3,4,0,LOCAL_CID,0,0x41,0};
    signaling(stop, 4);
    tick(TX_GAP_MS);
    assert(tx_count == 1 && !sent && !link.count); /* L2CAP reply first */
    tick(TX_GAP_MS);
    assert(sent == 0x406 && !link.peer_closed);
    disconnect(7, 0, 0x13);
    assert(link.state == WAIT && link.safe_wait);
}

static void rx_age(void)
{
    reset();
    now = UINT32_MAX - 19;
    online_as(7);
    tick(0);
    const uint8_t payload[] = {2,7,0x20,5,0,1,0,LOCAL_CID,0,0x42};
    inject(payload, sizeof payload);
    channel_work("remoted", 24);
    channel_work("proc", 3);
    tick(30); /* Wrap the hardware millisecond counter. */
    assert(requests == 1 && channel_bt_status().rx_idle_ms == 30);
    assert(channel_bt_status().max_poll_gap_ms == 30);
    uint8_t other_handle[sizeof payload];
    memcpy(other_handle, payload, sizeof payload);
    other_handle[1] = 8;
    tick(5);
    inject(other_handle, sizeof other_handle);
    assert(requests == 1 && channel_bt_status().rx_idle_ms == 35);
    disconnect(7, 0, 0x08);
    assert(channel_bt_status().rx_idle_ms == 0);
    assert(channel_bt_status().last_disconnect == 0x08);
    char report[MSG];
    channel_incident("0", report);
    assert(strstr(report, "reason=8") && strstr(report, "idle=35 gap=30"));
    assert(strstr(report, "max=remoted 24 ms"));
    online_as(8);
    tick(1100);
    channel_incident("0", report);
    assert(strstr(report, "reason=8") && strstr(report, "idle=35 gap=30"));
    channel_incident("1", report);
    assert(!strcmp(report, "(empty)"));
}

static void reconnect_online(void)
{
    reset();
    online_as(0); /* HCI connection handle zero is valid. */
    assert(channel_send((const uint8_t *)"x", 1));
    assert(channel_bt_status().may_reconnect);
    assert(channel_bt_do(BT_MENU_RECONNECT, now));
    assert(!channel_ready() && !link.count);
    tick(TX_GAP_MS - 1);
    assert(!tx_count);
    tick(1);
    assert(tx_count == 1 && sent == 0x406 && !get16(tx + 4));
    command_status(0x0406, 0);
    disconnect(1, 0, 0x13); /* Not ours */
    disconnect(0, 0x0c, 0); /* Failed; ACL is not known gone */
    tick(TX_GAP_MS);
    assert(link.state == BT_DROP_WAIT && tx_count == 1);
    disconnect(0, 0, 0x16);
    check_page(1);
    assert(channel_bt_status().last_disconnect == 0x16);

    uint8_t up[] = {4,3,11,0,0xbe,0x01,1,2,3,4,5,6,1,0};
    inject(up, sizeof up);
    assert(link.state == OPENING && link.have_handle && link.handle == 0x1be);
    tick(TX_GAP_MS);
    assert(tx[0] == 2 && tx[9] == 2); /* L2CAP Connection Request */
    const uint8_t opened[] = {3,1,8,0,0x41,0,LOCAL_CID,0,0,0,0,0};
    signal_acl(opened, sizeof opened);
    tick(TX_GAP_MS);
    assert(link.state == CONFIG && tx[9] == 4); /* Configuration Request */
    const uint8_t peer_cfg[] = {4,4,4,0,LOCAL_CID,0,0,0};
    signal_acl(peer_cfg, sizeof peer_cfg);
    const uint8_t cfg_reply[] = {5,2,6,0,LOCAL_CID,0,0,0,0,0};
    signal_acl(cfg_reply, sizeof cfg_reply);
    assert(channel_ready() && channel_bt_status().rx_idle_ms == 0);
}

static void pause_online(void)
{
    reset();
    online_as(7);
    assert(channel_bt_do(BT_MENU_PAUSE, now));
    tick(TX_GAP_MS);
    assert(tx_count == 1 && sent == 0x406);
    disconnect(7, 0, 0x16);
    tick(PAGE_RETRY_MS * 2);
    assert(link.state == PAUSED && tx_count == 1);
    assert(channel_bt_status().last_disconnect == 0x16);
    assert(channel_bt_do(BT_MENU_CONNECT, now));
    tick(PAGE_RETRY_MS - 1);
    assert(link.state == WAIT);
    tick(1);
    check_page(1);
}

static void reconnect_paused_or_waiting(void)
{
    reset();
    assert(!channel_bt_do(BT_MENU_RECONNECT, now));
    channel_start(peer);
    assert(channel_bt_do(BT_MENU_PAUSE, now));
    tick(PAGE_RETRY_MS + 1);
    assert(link.state == PAUSED && !tx_count);
    assert(channel_bt_do(BT_MENU_SCAN, now));
    tick(0);
    assert(sent == 0x0401);
    command_status(0x0401, 0);
    assert(!channel_bt_do(BT_MENU_RECONNECT, now));
    assert(channel_bt_do(BT_MENU_CANCEL, now));
    tick(TX_GAP_MS);
    assert(sent == 0x0402);
    const uint8_t done[] = {4,0x0e,4,1,2,4,0};
    inject(done, sizeof done);
    assert(link.state == PAUSED && channel_bt_status().busca == BT_BUSCA_CANCELLED);
    assert(channel_bt_do(BT_MENU_RECONNECT, now)); /* PAUSED, inquiry ended */
    tick(TX_GAP_MS);
    check_page(1);

    reset();
    channel_start(peer);
    assert(channel_bt_do(BT_MENU_RECONNECT, now)); /* WAIT, known idle */
    tick(0);
    check_page(1);
    command_status(0x0405, 0x0c);
    assert(link.state == WAIT && !link.safe_wait);
    assert(channel_bt_do(BT_MENU_RECONNECT, now)); /* WAIT, previous page unknown */
    tick(PAGE_RETRY_MS - 1);
    assert(link.state == WAIT && tx_count == 1);
    tick(1);
    check_page(2);
}

static void reconnect_unknown(void)
{
    reset();
    online_as(7);
    assert(channel_bt_do(BT_MENU_RECONNECT, now));
    tick(TX_GAP_MS);
    assert(sent == 0x406 && get16(tx + 4) == 7);
    tick(DROP_WAIT_MS);
    assert(link.state == BT_DROP_UNKNOWN && channel_bt_status().may_reconnect);
    tick(3 * DROP_WAIT_MS);
    assert(tx_count == 1 && !channel_bt_status().attempts);

    channel_bt_guard(1, now);
    assert(!channel_bt_status().may_reconnect && !channel_bt_do(BT_MENU_RECONNECT, now));
    channel_bt_guard(0, now);
    assert(channel_bt_do(BT_MENU_RECONNECT, now));
    tick(0);
    assert(tx_count == 2 && sent == 0x406);
    command_status(0x0406, 0x0c);
    assert(link.state == BT_DROP_UNKNOWN);

    assert(channel_bt_do(BT_MENU_RECONNECT, now));
    tick(TX_GAP_MS);
    assert(tx_count == 3 && sent == 0x406);
    command_status(0x0406, 0x02); /* Controller confirms the old handle is absent. */
    assert(link.state == WAIT && link.safe_wait && !link.have_handle);
    tick(TX_GAP_MS);
    check_page(1);
}

static void auto_drop_retry(void)
{
    reset();
    online_as(7);
    tick(20000);
    assert(tx_count == 1 && sent == 0x406);
    tick(2001);
    tick(0);
    assert(tx_count == 2 && sent == 0x406);
    tick(DROP_WAIT_MS);
    assert(link.state == BT_DROP_UNKNOWN && tx_count == 2);
    disconnect(7, 0, 0x13); /* A late confirmation still unblocks paging. */
    check_page(1);
}

static void flow_control(void)
{
    reset();
    channel_start(peer);
    channel_probe();
    tick(0);
    assert(sent == 0x1003);
    const uint8_t features[] = {4,14,12,1,3,16,0,0,0,0,6,128,1,0,0};
    inject(features, sizeof features);
    assert(link.local_modes == 31);
    tick(TX_GAP_MS);
    assert(sent == 0x1005);
    const uint8_t buffers[] = {4,14,11,1,5,16,0,0xff,3,0,2,0,0,0};
    inject(buffers, sizeof buffers);
    assert(link.credits == 2 && link.acl_size == 1023);
    online_as(7);
    uint8_t b = 42;
    for (int i = 0; i < 4; i++) assert(channel_send(&b, 1));
    tick(TX_GAP_MS);
    tick(TX_GAP_MS);
    tick(TX_GAP_MS);
    assert(link.in_flight == 2 && link.count == 2);
    const uint8_t completed[] = {4,19,5,1,7,0,1,0};
    inject(completed, sizeof completed);
    assert(link.count == 1 && link.completed == 1);
    tx_free = 0;
    inject(completed, sizeof completed);
    tick(20);
    assert(link.count == 1);
    tx_free = 1;
    tick(0);
    assert(!link.count);
    tx_free = 0;
    assert(channel_send(&b, 1));
    inject(completed, sizeof completed);
    assert(link.count == 1);
    inject(completed, sizeof completed);
    assert(!link.count && link.in_flight == 1 && link.early);
    tx_free = 1;
}

static void passive(void)
{
    reset();
    channel_start((const uint8_t[6]){0});
    tick(20);
    assert(sent == 0x1009);
    uint8_t addr[] = {4,14,10,1,9,16,0,1,2,3,4,5,6};
    inject(addr,sizeof addr);
    tick(20);
    assert(sent == 0xc1a && tx[4] == 2);
    uint8_t scan[] = {4,14,4,1,26,12,0};
    inject(scan,sizeof scan);
    tick(3000);
    char status[80];
    assert(channel_listener(status,sizeof status) && strstr(status,"06:05:04:03:02:01"));
    assert(link.state == WAIT);
    uint8_t incoming[] = {4,4,10,1,2,3,4,5,6,0,0,0,1};
    inject(incoming,sizeof incoming);
    tick(20);
    assert(sent == 0x409 && !memcmp(tx+4,peer,6));
    uint8_t complete[] = {4,3,11,0,35,0,1,2,3,4,5,6,1,0};
    inject(complete,sizeof complete);
    signal_acl((uint8_t[]){2,11,4,0,5,16,66,0},8);
    assert(link.state == OPENING);
    signal_acl((uint8_t[]){2,12,4,0,3,16,66,0},8);
    assert(link.state == CONFIG && link.remote == 66);
    signal_acl((uint8_t[]){4,13,4,0,64,0,0,0},8);
    signal_acl((uint8_t[]){5,2,6,0,64,0,0,0,0,0},10);
    assert(channel_ready());
    tick(5100);
    assert(!channel_ready());
}

int main(void)
{
    passive();
    flow_control();
    watchdog();
    peer_close();
    rx_age();
    reconnect_online();
    pause_online();
    reconnect_paused_or_waiting();
    reconnect_unknown();
    auto_drop_retry();
    return 0;
}
