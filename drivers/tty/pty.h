#pragma once
#include "pios/termios.h"

enum { PTY_QUEUE = 1024 };
struct pty {
    struct termios attr;
    struct winsize size;
    int foreground, session;
    unsigned head, ready, edit, start, used;
    /* A separate EOF marker keeps every byte, including NUL, representable. */
    uint16_t input[PTY_QUEUE];
    unsigned char output[PTY_QUEUE];
};
void pty_init(struct pty *, int, struct winsize);
int pty_receive(struct pty *, unsigned char, int *);
int pty_slave_read(struct pty *, void *, unsigned);
int pty_slave_write(struct pty *, const void *, unsigned);
unsigned pty_master_read(struct pty *, unsigned char *, unsigned);
