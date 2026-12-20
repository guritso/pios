#include <assert.h>
#include "lwip/netif.h"
#define MSG 208
#define BTSTACK_ACL_BUFFERS_FULL 12
static int blocked, result;
static unsigned writes;
static int bnep_can_send_packet_now(uint16_t cid) { return cid && !blocked; }
static int bnep_send(uint16_t cid, uint8_t *data, uint16_t len)
{
    assert(cid == 1 && len == 54);
    if (result)
        return result;
    assert(data[35] == ((writes < 3 || writes == 4) ? 22 : 80));
    writes++;
    return 0;
}
static unsigned ssh_listener_port(void) { return 22; }
#include "net/pan/tx.h"
struct stats_ lwip_stats;

u16_t pbuf_copy_partial(const struct pbuf *p, void *dest, u16_t len, u16_t offset)
{
    assert(!offset);
    if (len > p->len)
        len = p->len;
    memcpy(dest, p->payload, len);
    return len;
}

int main(void)
{
    uint8_t bytes[54] = {[12] = 8, [14] = 0x45, [23] = 6, [35] = 80};
    struct pbuf packet = {.payload = bytes, .tot_len = 54, .len = 54};
    assert(pan_output(NULL, &packet) == ERR_IF);
    tx_reset(1);
    for (int i = 0; i < 16; i++)
        assert(pan_output(NULL, &packet) == ERR_OK);
    assert(pan_output(NULL, &packet) == ERR_MEM);
    bytes[35] = 22;
    for (int i = 0; i < 4; i++)
        assert(pan_output(NULL, &packet) == ERR_OK);
    blocked = 1;
    tx_poll();
    blocked = 0;
    result = BTSTACK_ACL_BUFFERS_FULL;
    tx_poll();
    assert(!writes && fast.count == 4);
    result = 0;
    for (int i = 0; i < 20; i++)
        tx_poll();
    assert(writes == 20 && sent_ssh == 4 && full == 1);
    assert(pan_output(NULL, &packet) == ERR_OK);
    tx_reset(0);
    assert(!fast.count && !bulk.count);
    packet.tot_len = 1515;
    tx_reset(1);
    assert(pan_output(NULL, &packet) == ERR_VAL);
    char report[MSG];
    tx_stats(report);
    puts(report);
}
