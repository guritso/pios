#pragma once
#include <stdint.h>

#ifdef PIOS_PAN
#define BT_RAM_BASE 0x14364000u
#define BT_RAM_SIZE 0x4c000u
#else
#define BT_RAM_BASE 0x14374000u
#define BT_RAM_SIZE 0x3c000u
#endif
#define BT_IRAM_SIZE 0x37d4u
#define BT_CODE_SIZE 0x326c8u
#define BT_CONFIG_SIZE 0x110u

struct bt_packet {
    char magic[4];
    uint32_t iram[BT_IRAM_SIZE / 4];
    uint32_t code[BT_CODE_SIZE / 4];
    uint32_t config[BT_CONFIG_SIZE / 4];
};

void bt_test(const struct bt_packet *packet, char *status);
