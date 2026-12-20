#pragma once
#include <stdint.h>

/* SC6531E shared H4 mailboxes. One consumer only: resident L2CAP or the
 * standalone diagnostic, never both. Size fields are in bytes. */
#define BT_MMIO(addr) (*(volatile uint32_t *)(uintptr_t)(addr))
#define BT_SIGNAL BT_MMIO(0x8b000160)
#define BT_RX_SIZE BT_MMIO(0x301003f8)
#define BT_TX_SIZE BT_MMIO(0x301003fc)
#define BT_TX ((volatile uint8_t *)0x30100400)
#define BT_RX ((volatile uint8_t *)0x301005f4)

#define BT_MAPPING_BASE BT_MMIO(0x8b0002a8)
#define BT_MAPPING_SIZE BT_MMIO(0x8b0002b0)

/* The two senders use fixed HCI commands or at most LINK_MTU+9 bytes. */
static inline int bt_tx_free(void) { return BT_TX_SIZE == 0; }

static inline void bt_transmit(const uint8_t *data, unsigned size)
{
    for (unsigned i = 0; i < size; ++i)
        BT_TX[i] = data[i];
    BT_TX_SIZE = size;
    BT_SIGNAL |= 1u << 13;
}

static inline unsigned bt_receive_begin(void)
{
    unsigned n = BT_RX_SIZE;
    if (!n || n > 500)
        return 0;
    BT_SIGNAL |= 1u << 14;
    return n;
}

/* The payload is aligned shared SRAM, separate from the size and
 * doorbell registers. Read complete words only, preserving the tail. */
static inline uint32_t bt_receive_word(unsigned offset)
{
    return BT_MMIO(0x301005f4u + offset);
}

static inline uint8_t bt_receive_byte(unsigned offset)
{
    return BT_RX[offset];
}

static inline void bt_receive_end(void)
{
    BT_RX_SIZE = 0;
    BT_SIGNAL |= 1u << 12;
}
