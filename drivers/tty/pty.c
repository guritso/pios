#include <string.h>
#include "pios/proc.h"
#include "pty.h"

enum { END_LINE = 256, END_FILE = 512 };

void pty_init(struct pty *p, int session, struct winsize size)
{
    memset(p, 0, sizeof *p);
    p->foreground = p->session = session;
    p->size = size;
    p->attr = (struct termios){ICRNL, OPOST | ONLCR, ISIG | ICANON | ECHO,
                               {3, 28, 127, 21, 4, 0, 1, 26}};
}

static void emit(struct pty *p, unsigned char c)
{
    p->output[(p->start + p->used++) % PTY_QUEUE] = c;
}

static const char alt_enter[] = "\033[?1049h";
static const char cursor_hide[] = "\033[?25l";
static const char alt_leave[] = "\033[?1049l\033[?25h";

static unsigned output_limit(const struct pty *p)
{
    /* Always leave space to restore the display, even if the owner is killed
     * with a full output queue. The restore follows all pending frame bytes. */
    return PTY_QUEUE - (p->alt_owner ? sizeof alt_leave - 1 : 0);
}

int pty_enter_alt(struct pty *p, int pid, unsigned flags)
{
    if (p->alt_owner == pid) return 0;
    if (p->alt_owner) return -EBUSY_;
    unsigned hide = flags & TTY_ALT_HIDE_CURSOR ? sizeof cursor_hide - 1 : 0;
    if (PTY_QUEUE - p->used < sizeof alt_enter + sizeof alt_leave - 2 + hide)
        return -EAGAIN_;
    for (unsigned i = 0; i < sizeof alt_enter - 1; i++) emit(p, alt_enter[i]);
    for (unsigned i = 0; i < hide; i++) emit(p, cursor_hide[i]);
    p->alt_owner = pid;
    p->alt_saved_lflag = p->attr.c_lflag;
    p->attr.c_lflag &= ~(ICANON | ECHO);
    p->ready += p->edit;
    p->edit = 0;
    return 1;
}

void pty_leave_alt(struct pty *p, int pid)
{
    if (!pid || p->alt_owner != pid) return;
    for (unsigned i = 0; i < sizeof alt_leave - 1; i++) emit(p, alt_leave[i]);
    p->alt_owner = 0;
    p->alt_timed = 0;
    p->attr.c_lflag = p->alt_saved_lflag;
    /* Keys typed into the app do not become commands on the main screen. */
    p->head = p->ready = p->edit = 0;
}

int pty_slave_write(struct pty *p, const void *src, unsigned len)
{
    const unsigned char *s = src;
    unsigned i = 0;
    for (; i < len; ++i) {
        int cr = s[i] == '\n' && (p->attr.c_oflag & (OPOST | ONLCR)) == (OPOST | ONLCR);
        if (p->used + 1 + cr > output_limit(p)) break;
        if (cr) emit(p, '\r');
        emit(p, s[i]);
        if (!p->alt_owner) {
            if (s[i] == '\n' || s[i] == '\r') p->line_open = 0;
            else if (s[i] >= ' ') p->line_open = 1;
        }
    }
    return i;
}

unsigned pty_master_read(struct pty *p, unsigned char *dst, unsigned len)
{
    if (len > p->used) len = p->used;
    for (unsigned i = 0; i < len; i++) {
        dst[i] = p->output[p->start];
        p->start = (p->start + 1) % PTY_QUEUE;
    }
    p->used -= len;
    return len;
}

/* The master retries unconsumed input after draining echo/output. */
int pty_receive(struct pty *p, unsigned char c, int *sig)
{
    unsigned flags = p->attr.c_lflag;
    const unsigned char *cc = p->attr.c_cc;
    int canon = flags & ICANON, echo = flags & ECHO;
    *sig = 0;
    if ((p->attr.c_iflag & ICRNL) && c == '\r') c = '\n';
    if ((flags & ISIG) && c) {
        if (c == cc[VINTR]) *sig = SIGINT;
        if (c == cc[VQUIT]) *sig = SIGQUIT;
        if (c == cc[VSUSP]) *sig = SIGTSTP;
        if (*sig) {
            p->edit = p->ready = 0;
            if (echo) {
                char msg[] = {'^', c ^ 64, '\n'};
                pty_slave_write(p, msg, sizeof msg);
            }
            return 1;
        }
    }
    if (echo && output_limit(p) - p->used < 3) return 0;
    if (canon && c && (c == cc[VERASE] || c == cc[VKILL])) {
        if (p->edit) {
            if (c == cc[VKILL]) {
                p->edit = 0;
                if (echo) pty_slave_write(p, "\r\033[K", 4);
            } else {
                --p->edit;
                if (echo) pty_slave_write(p, "\b \b", 3);
            }
        }
        return 1;
    }
    int eof = canon && c && c == cc[VEOF];
    unsigned occupied = p->ready + p->edit;
    if (occupied == PTY_QUEUE) return 0;
    unsigned tail = (p->head + occupied) % PTY_QUEUE;
    if (eof && p->edit) {
        p->input[(tail + PTY_QUEUE - 1) % PTY_QUEUE] |= END_LINE;
    } else {
        if (canon && !eof && c != '\n' && occupied == PTY_QUEUE - 1)
            return !p->ready; /* reserve the delimiter for an overlong line */
        p->input[tail] = eof ? END_FILE : c;
        p->edit++;
        if (echo && !eof) pty_slave_write(p, &c, 1);
        if (canon && c == '\n') p->input[tail] |= END_LINE;
    }
    if (!canon || eof || c == '\n') {
        p->ready += p->edit;
        p->edit = 0;
    }
    return 1;
}

int pty_slave_read(struct pty *p, void *dst, unsigned len)
{
    if (!len) return 0;
    unsigned min = p->attr.c_lflag & ICANON ? 1 : p->attr.c_cc[VMIN];
    if (p->ready < (min < len ? min : len)) return -EAGAIN_;
    unsigned n = 0;
    while (p->ready && n < len) {
        unsigned c = p->input[p->head];
        p->head = (p->head + 1) % PTY_QUEUE;
        p->ready--;
        if (c & END_FILE) break;
        ((unsigned char *)dst)[n++] = c;
        if (c & END_LINE) break;
    }
    return n;
}
