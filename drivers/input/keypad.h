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

/* SC6531E KPD_KEY_STATUS (datasheet 6.6.5.2.11): each of four
 * slots holds a pressed bit and a row/column coordinate. Slots can
 * be reused or moved; a release must name the *previous* key, not
 * whatever coordinate happens to remain in the register afterward. */
static inline uint64_t keypad_pressed(uint32_t status)
{
    uint64_t pressed = 0;
    for (unsigned i = 0; i < 4; ++i) {
        unsigned slot = (status >> (8 * i)) & 255;
        if (slot & 128) {
            unsigned key = ((slot & 0x70) >> 1) | (slot & 7);
            pressed |= (uint64_t)1 << key;
        }
    }
    return pressed;
}

static inline void keypad_changes(uint64_t *previous, uint64_t current,
                                  const uint16_t *mapping, unsigned modifier,
                                  void (*event)(int, int))
{
    uint64_t changed = *previous ^ current;
    if (!changed) return;
    uint64_t released = *previous & changed;
    uint64_t pressed = current & changed;
    *previous = current;
    /* Deliver releases before presses, regardless of slot reassignment.
     * A modifier pressed in the same sample must precede its action key,
     * even if the action occupies an electrically earlier matrix cell. */
    for (unsigned down = 0; down < 2; ++down) {
        uint64_t keys = down ? pressed : released;
        if (down) {
            uint64_t mods = keys;
            for (unsigned key = 0; mods; ++key, mods >>= 1)
                if ((mods & 1) && mapping[key] == modifier) {
                    event(mapping[key], 1);
                    keys &= ~((uint64_t)1 << key);
                }
        }
        for (unsigned key = 0; keys; ++key, keys >>= 1)
            if ((keys & 1) && mapping[key]) event(mapping[key], (int)down);
    }
}
