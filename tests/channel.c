/* Exercise the real H4 state machine with a silent controller mailbox. */
#include <assert.h>
#include "drivers/bluetooth/mailbox.h"

static uint32_t now;
static unsigned sent;
uint32_t sys_timer_ms(void) { return now; }
static void capture(const uint8_t *data, unsigned size)
{
    assert(size >= 4);
    sent = data[0] == 1 ? data[1] | data[2] << 8 : 0;
}
#define bt_transmit capture
#define bt_receive_begin() 0
#include "net/bluetooth/channel.c"
void channel_request(const uint8_t *data, unsigned length) { (void)data; (void)length; }
void klog(const char *a, const char *b, const char *c) { (void)a; (void)b; (void)c; }

int main(void)
{
    link.handle = 7;
    now = UINT32_MAX - 10000;
    transition(ONLINE);
    link.sent = now;
    now += 19999;
    channel_poll();
    assert(channel_ready());
    ++now;
    channel_poll();
    assert(sent == 0x406 && !channel_ready());
    const uint8_t down[] = {4,5,4,0,7,0,0x13};
    event(down);
    now += 2000;
    channel_poll();
    assert(sent == 0x405 && link.state == PAGING);

    transition(ONLINE);
    const uint8_t stop[] = {6,3,4,0,LOCAL_CID,0,0x41,0};
    signaling(stop,4);
    now += 20;
    channel_poll();
    assert(!sent && !link.count);
    now += 20;
    channel_poll();
    assert(sent == 0x406 && !link.peer_closed);
    event(down);
    assert(link.state == WAIT && link.safe_wait);
    return 0;
}
