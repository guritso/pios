#pragma once
#include <stdint.h>

/* PiOS ABI. Only implemented flags are advertised. */
enum { TCGETS = 0x5401, TCSETS, TCSETSW, TCSETSF,
       TIOCGPGRP = 0x540f, TIOCSPGRP = 0x5410, TIOCGWINSZ = 0x5413, TIOCSWINSZ,
       TIOCGPTY = 0x5601, TIOCENTERALT, TIOCLEAVEALT, TIOCALTWAIT,
       TIOCGOPENLINE, TIOCSETLOCALPROMPT, TIOCSLOCALBIND, TIOCWAITSTORAGE, TIOCADDHISTORY };
/* The native login shell may wait for the pending storage mount and
 * authenticated package restoration; resumes also on mount failure. */
/* Only the physical VT's own login shell may register its auxiliary chord.
 * Empty path disables the action. Only canonical installed /bin names work. */
struct local_bind { uint32_t key; const char *path; };
/* TIOCENTERALT flags. Editors may leave the cursor visible. */
enum { TTY_ALT_HIDE_CURSOR = 1 };
enum { ISIG = 1, ICANON = 2, ECHO = 8, ICRNL = 256, OPOST = 1, ONLCR = 4 };
enum { VINTR, VQUIT, VERASE, VKILL, VEOF, VTIME, VMIN, VSUSP, NCCS };
struct termios {
    uint32_t c_iflag, c_oflag, c_lflag;
    unsigned char c_cc[NCCS];
};
struct winsize { uint16_t ws_row, ws_col, ws_xpixel, ws_ypixel; };

/* Owned, nonblocking PTY master (open O_RDWR). PTM_START with NULL runs
 * a login sh; ptm_exec starts another program on this fresh slave. */
enum { PTM_START = 0x5610, PTM_WAIT, PTM_WINSIZE = TIOCSWINSZ };
enum { PTM_OUTPUT = 1, PTM_INPUT = 2, PTM_HUP = 4 };
struct ptm_exec { const char *path; unsigned argc; char *const *argv; char *const *envp; };
