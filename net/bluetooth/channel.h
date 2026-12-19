#pragma once
#include <stdint.h>
#include "net/bluetooth/bt_menu.h"

/* RX fits a full H4 frame in one 500-byte mailbox. TX is independent. */
enum { LINK_MTU = 240, LINK_RX_MTU = 480 };
void channel_probe(void);
void channel_authenticated(void);
int channel_listener(char *out, unsigned cap);
void channel_report(char *out);
void channel_work(const char *task, unsigned elapsed);
void channel_incident(const char *page, char *out);
void channel_start(const uint8_t *peer);
void channel_poll(void);
int channel_ready(void);
int channel_idle(void);
/* Counts from this boot: accepted service RX and service TX sent to the
 * controller. No addresses, payloads or delivery acknowledgements. */
struct channel_stats {
    uint32_t rx, tx, polls;
    uint8_t connected, recent;
};
struct channel_stats channel_monitor(void);
int channel_send(const uint8_t *data, unsigned length);

/* Opaque per-session ticket for one specific queued response. A handoff
 * means it reached the controller mailbox, not that the host read it. */
struct channel_tx_ticket { uint32_t generation, serial; };
enum channel_tx_state { CHANNEL_TX_LOST, CHANNEL_TX_QUEUED, CHANNEL_TX_HANDED };
int channel_send_tracked(const uint8_t *data, unsigned length, struct channel_tx_ticket *ticket);
enum channel_tx_state channel_tx_status(const struct channel_tx_ticket *ticket, uint32_t *at_ms);
void channel_request(const uint8_t *data, unsigned length);
