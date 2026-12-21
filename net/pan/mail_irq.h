#pragma once
/* SC6531E host descriptor 0x042b380c. The IRQ handlers at 0x272bc
 * and 0x272de acknowledge the doorbells independently of HCI flow control.
 * Single CPU: scheduler and exception paths both run with IRQ masked. */
#define MAIL_RX (1u << 29)
#define MAIL_TX (1u << 30)
#define MAIL_LINES (MAIL_RX | MAIL_TX)
static unsigned armed, rx_pending, tx_completed, busy;
static unsigned rx_irqs, tx_irqs, unexpected_tx, sent, tx_late, last_nocp;
static unsigned last_rx, last_done, warned;

static int mail_ack(void)
{
    if (!armed) return 0;
    unsigned status = BT_MMIO(0x80000000u) & MAIL_LINES;
    if (!status) return 0;
    unsigned ack = 0;
    if (status & MAIL_TX) {
        ack |= 1u << 15;
        tx_irqs++;
        if (busy && !tx_completed) {
            tx_completed = 1;
            last_done = sys_now();
            if (last_done - sent >= 15) tx_late++;
        } else unexpected_tx++;
    }
    if (status & MAIL_RX) {
        ack |= 1u << 14;
        rx_irqs++;
        last_rx = sys_now();
        if (BT_RX_SIZE) rx_pending = 1;
        else ack |= 1u << 12;
    }
    BT_SIGNAL |= ack;
    return 1;
}

static void mail_enable(void)
{
    armed = 1;
    BT_MMIO(0x8000002cu) = MAIL_LINES;
    BT_MMIO(0x80000008u) |= MAIL_LINES;
    mail_ack();
}



static void mail_post(const uint8_t *frame, unsigned size)
{
    sent = sys_now();
    warned = tx_completed = 0;
    busy = 1;
    BT_TX_SIZE = size;
    for (unsigned i = 0; i < size; ++i) BT_TX[i] = frame[i];
    BT_SIGNAL |= 1u << 13;
}

static int mail_retire(void)
{
    if (!busy || !tx_completed) return 0;
    busy = tx_completed = 0;
    return 1;
}
