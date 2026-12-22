#pragma once
#include <stdint.h>

/* PiOS ABI. Only implemented flags are advertised. */
enum { TCGETS = 0x5401, TCSETS, TCSETSW, TCSETSF,
       TIOCGPGRP = 0x540f, TIOCGWINSZ = 0x5413, TIOCSWINSZ,
       TIOCGPTY = 0x5601, TIOCENTERALT, TIOCLEAVEALT, TIOCALTWAIT,
       TIOCGOPENLINE, TIOCSETLOCALPROMPT };
/* TIOCENTERALT flags. Editors may leave the cursor visible. */
enum { TTY_ALT_HIDE_CURSOR = 1 };
enum { ISIG = 1, ICANON = 2, ECHO = 8, ICRNL = 256, OPOST = 1, ONLCR = 4 };
enum { VINTR, VQUIT, VERASE, VKILL, VEOF, VTIME, VMIN, VSUSP, NCCS };
struct termios {
    uint32_t c_iflag, c_oflag, c_lflag;
    unsigned char c_cc[NCCS];
};
struct winsize { uint16_t ws_row, ws_col, ws_xpixel, ws_ypixel; };
