#pragma once
#include <stdint.h>

enum bt_arch_state { BT_ARCH_UNAVAILABLE, BT_ARCH_WAIT, BT_ARCH_BUSY,
                     BT_ARCH_CONNECTED, BT_ARCH_STOPPING, BT_ARCH_PAUSED,
                     BT_ARCH_UNKNOWN };
enum bt_busca_state { BT_BUSCA_NONE, BT_BUSCA_WAIT_LINK, BT_BUSCA_RUNNING, BT_BUSCA_STOPPING,
                      BT_BUSCA_DONE, BT_BUSCA_CANCELLED, BT_BUSCA_TIMEOUT,
                      BT_BUSCA_REJECTED, BT_BUSCA_UNKNOWN };
enum bt_menu_action { BT_MENU_NONE, BT_MENU_PAUSE, BT_MENU_CONNECT,
                      BT_MENU_SCAN, BT_MENU_CANCEL, BT_MENU_RECONNECT };

enum { BT_VIS_MAX = 8, BT_VIS_NAME = 19 };

struct bt_menu_status {
    enum bt_arch_state arch;
    enum bt_busca_state busca;
    uint32_t revision;
    uint8_t found, capped, hci_status;
    uint8_t may_pause, may_connect, may_scan, may_cancel;
    uint8_t last_disconnect, may_reconnect;
    /* Paging commands and maximum poll interval since boot. The RX age is
     * zero while disconnected or before a service packet reaches this link. */
    uint32_t attempts, rx_idle_ms, max_poll_gap_ms;
};

/* All control goes through the resident's H4 dispatcher, never the VUI. */
struct bt_menu_status channel_bt_status(void);
int channel_bt_do(enum bt_menu_action action, uint32_t now);
void channel_bt_guard(int blocked, uint32_t now);
const char *channel_bt_name(unsigned index);
