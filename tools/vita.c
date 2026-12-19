/* Linux frontend. The ARM PTY owns editing, job control and signals. */
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <termios.h>
#include <unistd.h>

static int linkfd, raw;
static struct termios saved;
static volatile sig_atomic_t resized = 1, stopping;
static const char hex[] = "0123456789abcdef";
static char response[256];

static void restore(void)
{
    if (raw) tcsetattr(0, TCSANOW, &saved);
    raw = 0;
}

static void notify(int sig)
{
    if (sig == SIGWINCH) resized = 1;
    else stopping = sig;
}

static void fail(const char *message)
{
    restore();
    fprintf(stderr, "vita: %s\n", message);
    exit(1);
}

#include "vita_bt.h"

static char *request(const char *cmd)
{
    if (*route) return bt_request(cmd);
    size_t len = strlen(cmd);
    if (send(linkfd, cmd, len, MSG_NOSIGNAL) != (ssize_t)len) fail("bridge write failed");
    ssize_t n;
    do n = recv(linkfd, response, sizeof response, MSG_TRUNC); while (n < 0 && errno == EINTR && !stopping);
    if (n > (ssize_t)sizeof response) fail("oversized bridge reply");
    if (n < 1 || response[n-1] != '\n') fail("lost bridge connection");
    response[n-1] = 0;
    if (!strncmp(response, "ENOTCONN", 8)) fail(response);
    return response;
}

static unsigned byte(const char *s)
{
    const char *a = strchr(hex, s[0]), *b = strchr(hex, s[1]);
    if (!*s || !s[1] || !a || !b) fail("invalid hexadecimal response");
    return (a-hex)*16 + (b-hex);
}

static void decode(const char *s)
{
    while (*s) {
        putchar(byte(s));
        s += 2;
    }
    if (fflush(stdout) || ferror(stdout)) fail("terminal write failed");
}

static void connect_bridge(int emu)
{
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    const char *home = getenv("HOME");
    if (!emu && !home) fail("HOME is unset");
    int count = emu ? snprintf(addr.sun_path+1, sizeof addr.sun_path-1,
                               "pios-emulator-v6-%u", getuid())
                    : snprintf(addr.sun_path, sizeof addr.sun_path,
                               "%s/.local/state/pios/console.sock", home);
    if (count < 0 || (size_t)count >= sizeof addr.sun_path-emu) fail("socket path too long");
    linkfd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (linkfd < 0 || connect(linkfd, (void *)&addr, offsetof(struct sockaddr_un, sun_path)+count+1))
        fail(strerror(errno));
    struct ucred cred;
    socklen_t size = sizeof cred;
    if (getsockopt(linkfd, SOL_SOCKET, SO_PEERCRED, &cred, &size) || cred.uid != getuid())
        fail("unexpected bridge owner");
    struct timeval timeout = {12,0};
    if (setsockopt(linkfd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout))
        fail("cannot set bridge timeout");
    if (strncmp(request("@open-tty/1"), "tty ", 4)) fail("private terminal unavailable");
}

static void once(char **args);

/* An already running pre-PTY image still accepts one command per frame.
 * Negotiate before consuming any input, never replay a command. */
static void message_session(void)
{
    restore();
    fprintf(stderr, "vita: bridge or image predates PTY support. Using command mode.\n");
    char *line = NULL;
    size_t cap = 0;
    while (!stopping) {
        if (isatty(0)) {
            fputs("vita> ", stdout);
            fflush(stdout);
        }
        if (getline(&line, &cap, stdin) < 0) break;
        line[strcspn(line, "\r\n")] = 0;
        if (!strcmp(line, "exit")) break;
        if (!line[0]) continue;
        if (strlen(line) > 111 || *line == '@') {
            fputs("vita: invalid command frame\n", stderr);
            continue;
        }
        char *args[] = {line, NULL};
        once(args);
    }
    free(line);
}

static void interactive(void)
{
    if (isatty(0)) {
        if (tcgetattr(0, &saved)) fail("cannot read terminal settings");
        struct termios t = saved;
        cfmakeraw(&t);
        if (tcsetattr(0, TCSANOW, &t)) fail("cannot enter raw mode");
        raw = 1;
    }
    unsigned char input[54];
    char cmd[112];
    int queued = 0, eof = 0, delay = 0, attached = 0;
    struct winsize last = {0};
    while (!stopping) {
        if (resized) {
            resized = 0;
            struct winsize size = {0};
            ioctl(0, TIOCGWINSZ, &size);
            last = size;
            snprintf(cmd, sizeof cmd, "@pty %04x%04x", size.ws_row ?: 24, size.ws_col ?: 80);
            char *reply = request(cmd);
            if (!attached && !strcmp(reply, "EINVAL")) {
                message_session();
                return;
            }
            if (strcmp(reply, "OK")) fail("PTY unavailable. Update the ARM image and bridge.");
            attached = 1;
        }
        if (resized) continue;
        if (!queued && !eof) {
            struct pollfd fd = {0, POLLIN, 0};
            int rc = poll(&fd, 1, delay);
            if (rc < 0 && errno == EINTR) continue;
            if (rc < 0) fail(strerror(errno));
            if (rc && (fd.revents & (POLLERR | POLLNVAL))) fail("terminal disconnected");
            if (rc) {
                queued = read(0, input, sizeof input);
                if (queued < 0) fail(strerror(errno));
                if (!queued) { eof = 1; input[queued++] = 4; }
            }
        } else if (delay) poll(NULL, 0, delay);
        /* POLLIN can arrive in the same turn as SIGWINCH. Publish the
         * dimensions before sending the keystrokes that triggered a read. */
        if (queued && raw) {
            struct winsize size;
            if (!ioctl(0, TIOCGWINSZ, &size) &&
                (size.ws_row != last.ws_row || size.ws_col != last.ws_col))
                resized = 1;
        }
        if (resized) continue;
        memcpy(cmd, "@io", 3);
        for (int i = 0; i < queued; i++) {
            cmd[3+2*i] = hex[input[i] >> 4];
            cmd[4+2*i] = hex[input[i] & 15];
        }
        cmd[3+2*queued] = 0;
        char *r = request(cmd);
        if ((*r != '+' && *r != '-') || strlen(r) < 3) fail("invalid PTY reply");
        int sent = byte(r+1);
        if (sent > queued) fail("invalid PTY acknowledgment");
        queued -= sent;
        memmove(input, input+sent, queued);
        decode(r+3);
        if (*r == '-') break;
        delay = r[3] || (queued && sent) ? 0 : (delay < 100 ? delay + 10 : 100);
    }
    restore();
}

/* Preserve the message API for scripts and one-shot samples. */
static void once(char **args)
{
    char cmd[112] = "";
    for (; *args; ++args) {
        if (strlen(cmd) + strlen(*args) + !!*cmd >= sizeof cmd) fail("command too long");
        if (*cmd) strcat(cmd, " ");
        strcat(cmd, *args);
    }
    if (*cmd == '@') fail("reserved terminal control");
    char *r = request(cmd);
    if (!strncmp(r, "\036queued ", 8) && strlen(r) == 16) {
        char ticket[9];
        strcpy(ticket, r+8);
        do {
            snprintf(cmd, sizeof cmd, "@%s %s", stopping ? "intr" : "wait", ticket);
            r = request(cmd);
            if (!strncmp(r, "pending\n\036hex ", 13)) decode(r+13);
            else if (!strncmp(r, "pending\n\036log ", 13)) { fputs(r+13, stdout); fflush(stdout); }
            else if (!strncmp(r, "pending", 7)) poll(NULL, 0, 100);
            else break;
        } while (!stopping);
        if (!strncmp(r, "done\n", 5)) r += 5;
    }
    if (!stopping) puts(r);
}

int main(int argc, char **argv)
{
    if (sodium_init() < 0) fail("libsodium unavailable");
    if (argc == 3 && !strcmp(argv[1],"--init-card")) {
        init_card(argv[2]);
        return 0;
    }
    const char *bt = NULL;
    int emu = 0, one_shot = 0;
    argv++;
    while (*argv) {
        if (!strcmp(*argv, "--emu")) emu = 1;
        else if (!strcmp(*argv,"--bt")) {
            if (!*++argv) fail("--bt requires a Bluetooth address");
            bt = *argv;
        }
        else if (!strcmp(*argv, "--once")) { one_shot = 1; argv++; break; }
        else if (!strcmp(*argv, "--require-private")) {}
        else if (!strcmp(*argv, "--help")) {
            puts("Usage: vita [--emu | --bt ADDRESS] [--once COMMAND ...]\n       vita --init-card MOUNTPOINT");
            return 0;
        } else break;
        argv++;
    }
    if (one_shot && !*argv) fail("--once requires a command");
    atexit(restore);
    struct sigaction action = {.sa_handler = notify};
    signal(SIGPIPE, SIG_IGN);
    sigaction(SIGWINCH, &action, NULL);
    sigaction(SIGINT, &action, NULL);
    sigaction(SIGTERM, &action, NULL);
    sigaction(SIGHUP, &action, NULL);
    if (bt && emu) fail("choose one transport");
    if (bt) connect_bt(bt);
    else connect_bridge(emu);
    if (*argv) once(argv); else interactive();
    request(bt ? "@close" : "@close-tty/1");
    sodium_memzero(session_key, sizeof session_key);
    close(linkfd);
    return stopping ? 128 + stopping : 0;
}
