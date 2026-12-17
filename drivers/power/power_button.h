#pragma once
#include <stdint.h>

enum power_action { IDLE, COUNTDOWN, RELEASE, POWER_OFF };
struct power_button {
    uint32_t since, released;
    int armed, held, confirmed, releasing;
};

/* Ignore a key held at boot or during an update. Require a stable release. */
static inline enum power_action power_sample(struct power_button *b,
                                            uint32_t now, int down, int busy)
{
    if (busy) {
        b->armed = b->held = 0;
        b->confirmed = b->releasing = 0;
        return IDLE;
    }
    if (!down) {
        if (b->confirmed) {
            if (!b->releasing) {
                b->releasing = 1;
                b->released = now;
            }
            return now - b->released >= 50 ? POWER_OFF : RELEASE;
        }
        b->armed = 1;
        b->held = 0;
        return IDLE;
    }
    if (!b->armed)
        return IDLE;
    b->releasing = 0;
    if (!b->held) {
        b->held = 1;
        b->since = now;
    }
    if (now - b->since >= 3000)
        b->confirmed = 1;
    return b->confirmed ? RELEASE : now - b->since >= 400 ? COUNTDOWN : IDLE;
}
