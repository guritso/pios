/* One SSH connection, driven from the cooperative poll loop. */
#include "crypto/monocypher.h"
#include "lwip/tcp.h"
#include "pan.h"
#include "pios.h"
#include "pios/proc.h"
#include <stdio.h>
#include <string.h>
#include <wolfssh/error.h>
#include <wolfssh/ssh.h>
#include <wolfssl/wolfcrypt/pwdbased.h>
#include <wolfssl/wolfcrypt/sha256.h>

static WOLFSSH_CTX *context;
static WOLFSSH *session;
static struct tcp_pcb *client;
static uint8_t password[48], rx[TCP_WND], input[54], output_buf[MSG];
static unsigned used, in_len, out_len, started, failures, rows, cols;
static int tty = -1, closed, exiting;
static int receive(WOLFSSH *s, void *dst, word32 n, void *ctx)
{
    (void)s;
    (void)ctx;
    if (!used)
        return WS_CBIO_ERR_WANT_READ;
    if (n > used)
        n = used;
    memcpy(dst, rx, n);
    memmove(rx, rx + n, used - n);
    used -= n;
    tcp_recved(client, n);
    return n;
}
static int transmit(WOLFSSH *s, void *src, word32 n, void *ctx)
{
    (void)s;
    (void)ctx;
    if (n > tcp_sndbuf(client))
        n = tcp_sndbuf(client);
    if (!n)
        return WS_CBIO_ERR_WANT_WRITE;
    err_t err = tcp_write(client, src, n, TCP_WRITE_FLAG_COPY);
    if (err == ERR_MEM)
        return WS_CBIO_ERR_WANT_WRITE;
    if (err)
        return WS_CBIO_ERR_GENERAL;
    tcp_output(client);
    return n;
}
static int authenticate(byte method, WS_UserAuthData *data, void *ctx)
{
    (void)ctx;
    if (method != WOLFSSH_USERAUTH_PASSWORD || failures >= 3)
        return WOLFSSH_USERAUTH_FAILURE;
    failures++;
    WS_UserAuthData_Password *p = &data->sf.password;
    if (data->usernameSz != 4 || memcmp(data->username, "root", 4) || !p->passwordSz ||
        p->passwordSz > 256 || p->hasNewPassword)
        return WOLFSSH_USERAUTH_FAILURE;
    byte key[32];
    int ok = wc_PBKDF2(key, p->password, p->passwordSz, password, 16, 10000, 32, WC_SHA256) == 0 &&
             !crypto_verify32(key, password + 16);
    crypto_wipe(key, sizeof key);
    if (!ok)
        klog("sshd", "password", "rejected");
    return ok ? WOLFSSH_USERAUTH_SUCCESS : WOLFSSH_USERAUTH_FAILURE;
}
static int types(WOLFSSH *s, void *ctx)
{
    (void)s;
    (void)ctx;
    return WOLFSSH_USERAUTH_PASSWORD;
}
static int resize(WOLFSSH *s, word32 w, word32 h, word32 x, word32 y, void *ctx)
{
    (void)s;
    (void)x;
    (void)y;
    (void)ctx;
    if (w && h && w <= 65535 && h <= 65535) {
        cols = w;
        rows = h;
    }
    if (tty >= 0) {
        char cmd[24], reply[MSG];
        snprintf(cmd, sizeof cmd, "@pty %04x%04x", rows, cols);
        tty_master(tty, cmd, reply);
        if (strcmp(reply, "OK"))
            return WS_FATAL_ERROR;
    }
    return WS_SUCCESS;
}
static err_t incoming(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err)
{
    (void)arg;
    (void)pcb;
    (void)err;
    if (!p) {
        closed = 1;
        return ERR_OK;
    }
    if (p->tot_len > sizeof rx - used)
        return ERR_MEM;
    used += pbuf_copy_partial(p, rx + used, p->tot_len, 0);
    pbuf_free(p);
    return ERR_OK;
}
static void lost(void *arg, err_t err)
{
    (void)arg;
    (void)err;
    client = NULL;
    closed = 1;
}
static err_t accept_client(void *arg, struct tcp_pcb *pcb, err_t err)
{
    (void)arg;
    if (err || !pcb)
        return ERR_VAL;
    if (session || !(session = wolfSSH_new(context))) {
        tcp_abort(pcb);
        return ERR_ABRT;
    }
    client = pcb;
    used = in_len = out_len = failures = closed = exiting = 0;
    started = uptime_ms;
    rows = 24;
    cols = 80;
    tcp_recv(pcb, incoming);
    tcp_err(pcb, lost);
    tcp_nagle_disable(pcb);
    wolfSSH_SetTerminalResizeCb(session, resize);
    klog("sshd", "tcp", "accepted");
    return ERR_OK;
}
int ssh_start(void)
{
    uint8_t host[256];
    int n = pan_read("1:/etc/host.der", host, sizeof host);
    if (!n || pan_read("1:/etc/ssh.pwd", password, 48) != 48 || wolfSSH_Init() != WS_SUCCESS)
        goto failed;
    context = wolfSSH_CTX_new(WOLFSSH_ENDPOINT_SERVER, NULL);
    if (!context || wolfSSH_CTX_UsePrivateKey_buffer(context, host, n, WOLFSSH_FORMAT_ASN1) ||
        wolfSSH_CTX_SetWindowPacketSize(context, 8192, 4096))
        goto failed;
    crypto_wipe(host, sizeof host);
    wolfSSH_SetUserAuth(context, authenticate);
    wolfSSH_SetUserAuthTypes(context, types);
    wolfSSH_SetIORecv(context, receive);
    wolfSSH_SetIOSend(context, transmit);
    struct tcp_pcb *pcb = tcp_new();
    if (!pcb)
        goto failed;
    if (tcp_bind(pcb, IP_ADDR_ANY, 22)) {
        tcp_abort(pcb);
        goto failed;
    }
    struct tcp_pcb *listener = tcp_listen(pcb);
    if (!listener) {
        tcp_abort(pcb);
        goto failed;
    }
    tcp_accept(listener, accept_client);
    return 1;
failed:
    crypto_wipe(host, sizeof host);
    if (context)
        wolfSSH_CTX_free(context);
    context = NULL;
    klog("sshd", "start", "check host.der, ssh.pwd and memory");
    return 0;
}
static int retry(int rc)
{
    int e = rc == WS_FATAL_ERROR ? wolfSSH_get_error(session) : rc;
    if (e == WS_WANT_READ || e == WS_WANT_WRITE || e == WS_REKEYING || e == WS_WINDOW_FULL)
        return 1;
    char msg[32];
    snprintf(msg, sizeof msg, "error %d", e);
    klog("sshd", "session", msg);
    return 0;
}
static unsigned digit(char c) { return c <= '9' ? c - '0' : c - 'a' + 10; }
static unsigned byte_at(const char *p) { return 16 * digit(p[0]) + digit(p[1]); }
void ssh_poll(int up)
{
    if (!session)
        return;
    if (!up || closed)
        goto end;
    if (tty < 0) {
        if (uptime_ms - started > 60000 || failures >= 3)
            goto end;
        int rc = wolfSSH_accept(session);
        if (rc != WS_SUCCESS) {
            if (retry(rc))
                return;
            goto end;
        }
        WS_SessionType type = wolfSSH_GetSessionType(session);
        if (type != WOLFSSH_SESSION_SHELL && type != WOLFSSH_SESSION_TERMINAL)
            goto end;
        int pid = tty_session_open();
        if (pid <= 0)
            goto end;
        tty = tty_session_lookup(pid);
        if (tty < 0 || resize(session, cols, rows, 0, 0, NULL))
            goto end;
        klog("sshd", "root", "login");
    }
    if (out_len) {
        int n = wolfSSH_stream_send(session, output_buf, out_len);
        if (n <= 0) {
            if (retry(n))
                return;
            goto end;
        }
        if ((unsigned)n > out_len)
            goto end;
        out_len -= n;
        memmove(output_buf, output_buf + n, out_len);
        if (out_len)
            return;
    }
    if (exiting) {
        wolfSSH_shutdown(session);
        goto end;
    }
    if (!in_len) {
        int n = wolfSSH_stream_read(session, input, sizeof input);
        if (n > 0)
            in_len = n;
        else if (!retry(n))
            goto end;
    }
    static const char hex[] = "0123456789abcdef";
    char cmd[112] = "@io", reply[MSG];
    for (unsigned i = 0; i < in_len; i++) {
        cmd[3 + 2 * i] = hex[input[i] >> 4];
        cmd[4 + 2 * i] = hex[input[i] & 15];
    }
    tty_master(tty, cmd, reply);
    if (*reply != '+' && *reply != '-')
        goto end;
    exiting = *reply == '-';
    unsigned consumed = byte_at(reply + 1);
    if (consumed > in_len)
        goto end;
    in_len -= consumed;
    memmove(input, input + consumed, in_len);
    for (char *p = reply + 3; *p; p += 2)
        output_buf[out_len++] = byte_at(p);
    return;
end:
    if (tty >= 0)
        tty_session_close(tty);
    tty = -1;
    wolfSSH_free(session);
    session = NULL;
    if (client) {
        tcp_recv(client, NULL);
        tcp_err(client, NULL);
        if (tcp_close(client) != ERR_OK)
            tcp_abort(client);
        client = NULL;
    }
    klog("sshd", "session", "closed");
}
