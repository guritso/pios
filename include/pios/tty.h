#pragma once

/* Keep the tty1/legacy-remote/pts ABI. Additional local consoles
 * occupy a disjoint ID range, never allocated by remote sessions. */
enum terminal {
    TTY_LOCAL, TTY_REMOTE, TTY_FIRST_TAB,
    TTY_VT_BASE = 0x40000000, TTY_VT_COUNT = 4
};

static inline unsigned tty_vt_number(int tty)
{
    if (tty == TTY_LOCAL) return 1;
    if (tty >= TTY_VT_BASE && tty < TTY_VT_BASE + TTY_VT_COUNT - 1)
        return (unsigned)(tty - TTY_VT_BASE) + 2;
    return 0;
}

static inline int tty_vt_id(unsigned slot)
{
    return slot ? (int)(TTY_VT_BASE + slot - 1) : TTY_LOCAL;
}
