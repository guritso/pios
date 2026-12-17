#pragma once
#include <stdint.h>
#include "syscode.h"

static inline void keypad_init(void)
{
    uint8_t keys[64];
    sys_getkeymap(keys);
    for (int i = 0; i < 64; ++i) {
        sys_data.keytrn[0][i] = keys[i];
        sys_data.keytrn[1][i] = keys[i];
    }
}
