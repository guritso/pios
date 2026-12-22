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
int cm4_send(uint16_t cid,uint8_t *p,uint16_t n) {return bnep_send(cid,p,n);}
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
    unsigned start = UINT32_MAX - 1000u;
    blocked = 1;
    assert(tx_health_check(start) == TX_OK);
    assert(tx_health_check(start + 1999) == TX_OK);
    assert(tx_health_check(start + 2000) == TX_WARN);
    assert(tx_health_check(start + 29999) == TX_OK);
    assert(tx_health_check(start + 30000) == TX_STALLED);
    assert(tx_health_check(start + 31000) == TX_OK);
    tx_poll();
    blocked = 0;
    result = BTSTACK_ACL_BUFFERS_FULL;
    tx_poll();
    assert(!writes && fast.count == 4);
    result = 0;
    tx_poll();
    assert(tx_health_check(start + 32000) == TX_OK);
    assert(tx_health_check(start + 33000) == TX_OK);
    for (int i = 1; i < 20; i++)
        tx_poll();
    assert(tx_health_check(start + 90000) == TX_OK);
    assert(writes == 20 && sent_ssh == 4 && full == 1);
    assert(pan_output(NULL, &packet) == ERR_OK);
    assert(tx_health_check(10) == TX_OK);
    tx_reset(0);
    assert(tx_health_check(40000) == TX_OK);
    assert(!fast.count && !bulk.count);
    packet.tot_len = 1515;
    tx_reset(1);
    assert(pan_output(NULL, &packet) == ERR_VAL);
    packet.tot_len = 54;
    bytes[35] = 80;
    bytes[17] = 40;
    bytes[46] = 0x50;
    bytes[47] = 0x10;
    bytes[48] = 1;
    bulk.head = bulk.limit - 1;
    for (unsigned i = 1; i <= 5; i++) {
        bytes[45] = i;
        assert(pan_output(NULL, &packet) == ERR_OK);
    }
    assert(bulk.count == 2 && merged == 3 && bulk.slots[0].data[45] == 5);
    /* Duplicate ACKs must still reach the sender. */
    assert(pan_output(NULL, &packet) == ERR_OK && bulk.count == 3);
    bytes[45]++;
    assert(pan_output(NULL, &packet) == ERR_OK && bulk.count == 4);
    uint8_t last[54];
    memcpy(last, bytes, 54);
    bytes[45]++;
    assert(ack_advances(last, bytes));
    unsigned offsets[] = {0, 17, 20, 21, 23, 26, 30, 34, 36, 38, 46, 47, 49, 52};
    for (unsigned i = 0; i < sizeof offsets / sizeof offsets[0]; i++) {
        bytes[offsets[i]] ^= 1;
        assert(!ack_advances(last, bytes));
        bytes[offsets[i]] ^= 1;
    }
    memset(last + 42, 255, 4);
    assert(ack_advances(last, bytes));
    assert(!ack_advances(bytes, last));
    tx_reset(1);
    assert(cm4_queue(bytes,54) && bulk.slots[0].encoded);
    assert(!cm4_queue(bytes,592));
    assert(tx_health_check(0xfffffff0u)==TX_OK);
    assert(tx_health_check(1990)==TX_WARN);
    assert(tx_health_check(30000)==TX_STALLED);
    tx_reset(0);
    assert(tx_health_check(30001)==TX_OK && !bulk.count);
    char report[MSG];
    tx_stats(report);
    puts(report);
}
