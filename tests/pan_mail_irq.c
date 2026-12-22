#include <assert.h>
#include <stdint.h>
#include <string.h>
static unsigned regs[12], now, BT_RX_SIZE, BT_TX_SIZE, BT_SIGNAL;
static uint8_t BT_TX[500];
#define BT_MMIO(addr) regs[((addr) - 0x80000000u) / 4]
static unsigned sys_now(void) { return now; }
#include "mail_irq.h"

int main(void)
{
    regs[0] = MAIL_TX;
    regs[2] = 1u << 22;
    assert(!mail_ack());
    mail_enable();
    assert(regs[2] == (MAIL_LINES | (1u << 22)));
    assert(regs[11] == MAIL_LINES && unexpected_tx == 1 && !mail_retire());
    regs[0] = 0;
    BT_SIGNAL = 0;
    now = UINT32_MAX - 4;
    uint8_t frame[500] = {2, 3, 4};
    mail_post(frame, sizeof frame);
    assert(BT_SIGNAL == (1u << 13) && BT_TX_SIZE == 500);
    assert(!memcmp(frame, BT_TX, 500));
    now = 30000;
    last_nocp = now;
    BT_TX_SIZE = 0;
    assert(!mail_ack() && !mail_retire() && busy);
    regs[0] = MAIL_RX;
    BT_SIGNAL = 0;
    assert(mail_ack() && !rx_pending && BT_SIGNAL == (5u << 12));
    assert(!mail_retire());
    BT_RX_SIZE = 500;
    regs[0] = MAIL_LINES;
    BT_SIGNAL = 0;
    assert(mail_ack() && rx_pending && BT_SIGNAL == (3u << 14));
    assert(mail_ack() && unexpected_tx == 2);
    assert(mail_retire() && !mail_retire() && !busy && tx_late == 1);
    assert(last_done == now && last_rx == now && warned == 0);
    mail_post(frame, 1);
    assert(!mail_retire());
}
