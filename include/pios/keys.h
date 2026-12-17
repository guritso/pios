#pragma once

/* Matrix codes in the Vita IV firmware (flash 0x905fc), also used by
 * the FPDoom keymap. Power has a separate EIC, not a remote matrix key. */
enum vita_key {
    VITA_DIAL = 0x01,
    VITA_UP = 0x04,
    VITA_DOWN = 0x05,
    /* SDK logical arrows; these two codes are absent in the Vita IV matrix. */
    VITA_LEFT = 0x06,
    VITA_RIGHT = 0x07,
    VITA_SOFT_LEFT = 0x08,
    VITA_SOFT_RIGHT = 0x09,
    VITA_OK = 0x0d,
    VITA_UNKNOWN = 0x2b
};
