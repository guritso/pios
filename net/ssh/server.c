/* Multiple concurrent SSH connections, driven from the cooperative poll loop. */
#include "pios/memory.h"
#include "crypto/monocypher.h"
#include "lwip/tcp.h"
#include "lwip/stats.h"
#include "pios/storage.h"
#include "pios.h"
#include "config.h"
#include "pios/sysconfig.h"
#include <wolfssl/wolfcrypt/coding.h>
#include "pios/service.h"
#include "pios/proc.h"
#include "pios/fd.h"
#include "net/pan/https.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wolfssh/error.h>
#include <wolfssh/ssh.h>
#include <wolfssh/wolfsftp.h>
#include <wolfssl/wolfcrypt/pwdbased.h>
#include <wolfssl/wolfcrypt/sha256.h>

struct rx_block {
    struct rx_block *next;
    unsigned pos, len;
    uint8_t bytes[];
};
struct ssh_client {
    struct ssh_client *next;
    WOLFSSH *session;
    struct proc *sftp_files;
    struct tcp_pcb *pcb;
    struct rx_block *first, *last;
    uint8_t input[128], output_buf[1024];
    unsigned used, in_len, out_len, started, failures, rows, cols;
    int tty, closed, exiting, exec, pipes, stream, eof, want_rx;
    struct pfd peer[3];
};

static struct ssh_config cfg;
static WOLFSSH_CTX *context;
static struct ssh_client *clients;
static struct ssh_client *handshake;
int ssh_handshake_busy(void) { return handshake != NULL; }
static int handshake_result, stop_pending;
static struct tcp_pcb *listener;
static unsigned accepted, rejected, lost_count, blocked;
static char last_failure[44] = "none";

static void problem(const char *where, int code)
{
    snprintf(last_failure, sizeof last_failure, "%s %d", where, code);
    klog("sshd", "error", last_failure);
}

static void ssh_info(char *out)
{
    unsigned n = 0, used = 0;
    for (struct ssh_client *c = clients; c; c = c->next) {
        n++;
        used += c->used;
    }
    snprintf(out, MSG,
             "sshd %s clients %u\naccepted %u rejected %u\nlost %u busy %u rx %u\nlast %s\nport %u keys %u pass %u",
             listener ? "listening" : "off", n, accepted, rejected, lost_count, blocked, used,
             last_failure, cfg.port, cfg.pubkey, cfg.password);
}

static uint8_t password[48];

static int receive(WOLFSSH *s, void *dst, word32 n, void *ctx)
{
    (void)s;
    struct ssh_client *c = ctx;
    if (!c || c->closed || !c->used)
        return WS_CBIO_ERR_WANT_READ;
    struct rx_block *block = c->first;
    if (n > block->len - block->pos)
        n = block->len - block->pos;
    memcpy(dst, block->bytes + block->pos, n);
    block->pos += n;
    c->used -= n;
    if (block->pos == block->len) {
        c->first = block->next;
        if (!c->first)
            c->last = NULL;
        free(block);
    }
    if (c->pcb)
        tcp_recved(c->pcb, n);
    return n;
}
static int transmit(WOLFSSH *s, void *src, word32 n, void *ctx)
{
    (void)s;
    struct ssh_client *c = ctx;
    if (!c || c->closed || !c->pcb)
        return WS_CBIO_ERR_GENERAL;
    if (n > tcp_sndbuf(c->pcb))
        n = tcp_sndbuf(c->pcb);
    if (!n)
        return WS_CBIO_ERR_WANT_WRITE;
    err_t err = tcp_write(c->pcb, src, n, TCP_WRITE_FLAG_COPY);
    if (err == ERR_MEM) {
        blocked++;
        return WS_CBIO_ERR_WANT_WRITE;
    }
    if (err)
        return WS_CBIO_ERR_GENERAL;
    tcp_output(c->pcb);
    return n;
}
static int authenticate(byte method, WS_UserAuthData *data, void *ctx)
{
    struct ssh_client *c = ctx;
    if (!c || !data || c->failures >= cfg.max_tries || data->usernameSz != 4 ||
        memcmp(data->username, "root", 4))
        return WOLFSSH_USERAUTH_FAILURE;
    if (method == WOLFSSH_USERAUTH_PUBLICKEY && cfg.pubkey) {
        const WS_UserAuthData_PublicKey *pk = &data->sf.publicKey;
        const char *algo = NULL;
        if (pk->publicKeyTypeSz == 11 && !memcmp(pk->publicKeyType, "ssh-ed25519", 11) &&
            pk->publicKeySz == 51)
            algo = "ssh-ed25519";
        if (pk->publicKeyTypeSz == 19 && !memcmp(pk->publicKeyType, "ecdsa-sha2-nistp256", 19) &&
            pk->publicKeySz == 104)
            algo = "ecdsa-sha2-nistp256";
        byte encoded[145];
        word32 n = sizeof encoded - 1;
        /* wolfSSH separately verifies the signature after authorization. */
        if (algo && !pk->isCert &&
            !Base64_Encode_NoNl(pk->publicKey, pk->publicKeySz, encoded, &n) &&
            n < sizeof encoded) {
            encoded[n] = 0;
            if (ssh_authorized(cfg.authorized, algo, (char *)encoded) == 1)
                return WOLFSSH_USERAUTH_SUCCESS;
        }
        c->failures++;
        klog("sshd", "publickey", "rejected");
        return WOLFSSH_USERAUTH_INVALID_PUBLICKEY;
    }
    if (method != WOLFSSH_USERAUTH_PASSWORD || !cfg.password)
        return WOLFSSH_USERAUTH_FAILURE;
    c->failures++;
    WS_UserAuthData_Password *p = &data->sf.password;
    if (!p->passwordSz || p->passwordSz > 256 || p->hasNewPassword)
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
    return (cfg.password ? WOLFSSH_USERAUTH_PASSWORD : 0) |
           (cfg.pubkey ? WOLFSSH_USERAUTH_PUBLICKEY : 0);
}
static int check_exec(WOLFSSH_CHANNEL *ch, void *ctx)
{
    (void)ctx;
    const char *cmd = wolfSSH_ChannelGetSessionCommand(ch);
    word32 n = wolfSSH_ChannelGetSessionCommandSz(ch);
    if (!cmd || n >= PROC_ARG_BYTES - 6 || strlen(cmd) != n)
        return WS_FATAL_ERROR;
    for (word32 i = 0; i < n; i++)
        if (cmd[i] == '\r' || cmd[i] == '\n')
            return WS_FATAL_ERROR;
    return WS_SUCCESS;
}
static int resize(WOLFSSH *s, word32 w, word32 h, word32 x, word32 y, void *ctx)
{
    (void)s;
    (void)x;
    (void)y;
    struct ssh_client *c = ctx;
    if (!c)
        return WS_FATAL_ERROR;
    if (w && h && w <= 65535 && h <= 65535) {
        c->cols = w;
        c->rows = h;
    }
    if (c->tty >= 0 && !c->pipes) {
        char cmd[24], reply[MSG];
        snprintf(cmd, sizeof cmd, "@pty %04x%04x", c->rows, c->cols);
        tty_master(c->tty, cmd, reply);
        if (strcmp(reply, "OK"))
            return WS_FATAL_ERROR;
    }
    return WS_SUCCESS;
}
static err_t incoming(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err)
{
    struct ssh_client *c = arg;
    (void)pcb;
    (void)err;
    if (!c) {
        if (p)
            pbuf_free(p);
        return ERR_OK;
    }
    if (!p) {
        klog("sshd", "tcp", "peer FIN");
        c->closed = 1;
        return ERR_OK;
    }
    /* Keep the large download window without preallocating it per login.
     * Release lwIP pool packets now, but return TCP credit only as SSH reads. */
    if (p->tot_len > TCP_WND - c->used) {
        blocked++;
        return ERR_MEM;
    }
    struct rx_block *block = kmalloc(MEM_SSH, sizeof *block + p->tot_len);
    if (!block) {
        blocked++;
        return ERR_MEM;
    }
    block->pos = 0;
    block->next = NULL;
    block->len = pbuf_copy_partial(p, block->bytes, p->tot_len, 0);
    if (c->last)
        c->last->next = block;
    else
        c->first = block;
    c->last = block;
    c->used += block->len;
    pbuf_free(p);
    return ERR_OK;
}
static void lost(void *arg, err_t err)
{
    struct ssh_client *c = arg;
    (void)err;
    if (!c)
        return;
    lost_count++;
    problem("tcp", err);
    c->pcb = NULL;
    c->closed = 1;
}
static err_t accept_client(void *arg, struct tcp_pcb *pcb, err_t err)
{
    (void)arg;
    if (err || !pcb)
        return ERR_VAL;
    if (stop_pending) {
        tcp_abort(pcb);
        return ERR_ABRT;
    }
    struct ssh_client *c = kcalloc(MEM_SSH, 1, sizeof *c);
    if (!c) {
        rejected++;
        problem("client allocation", ERR_MEM);
        tcp_abort(pcb);
        return ERR_ABRT;
    }
    accepted++;
    tcp_setprio(pcb, TCP_PRIO_MAX);
    ip_set_option(pcb, SOF_KEEPALIVE);
    pcb->keep_idle = 30000;
    pcb->keep_intvl = 10000;
    pcb->keep_cnt = 5;
    c->pcb = pcb;
    c->tty = -1;
    c->started = uptime_ms;
    c->rows = 24;
    c->cols = 80;
    c->next = clients;
    clients = c;
    tcp_arg(pcb, c);
    tcp_recv(pcb, incoming);
    tcp_err(pcb, lost);
    tcp_nagle_disable(pcb);
    klog("sshd", "tcp", "accepted");
    return ERR_OK;
}

/* A TCP callback cannot enter wolfSSH while a prior call is suspended. */
static int open_session(struct ssh_client *c)
{
    c->session = wolfSSH_new(context);
    if (!c->session) {
        rejected++;
        problem("wolfSSH allocation", ERR_MEM);
        return 0;
    }
    wolfSSH_SetIOReadCtx(c->session, c);
    wolfSSH_SetIOWriteCtx(c->session, c);
    wolfSSH_SetUserAuthCtx(c->session, c);
    wolfSSH_SetTerminalResizeCb(c->session, resize);
    wolfSSH_SetTerminalResizeCtx(c->session, c);
    return 1;
}
static int ssh_start(void)
{
    int initialized = 0;
    uint8_t host[256];
    const struct sysconfig *paths = sysconfig_read();
    int n = paths ? fat_read_record(paths->host, host, sizeof host) : 0;
    if (!n || !ssh_config_load(&cfg) ||
        (cfg.password && fat_read_record(paths->password, password, 48) != 48) ||
        wolfSSH_Init() != WS_SUCCESS)
        goto failed;
    initialized = 1;
    context = wolfSSH_CTX_new(WOLFSSH_ENDPOINT_SERVER, NULL);
    if (!context || wolfSSH_CTX_UsePrivateKey_buffer(context, host, n, WOLFSSH_FORMAT_ASN1) ||
        wolfSSH_CTX_SetWindowPacketSize(context, 8192, 4096))
        goto failed;
    crypto_wipe(host, sizeof host);
    wolfSSH_CTX_SetChannelReqExecCb(context, check_exec);
    wolfSSH_SetUserAuth(context, authenticate);
    wolfSSH_SetUserAuthTypes(context, types);
    wolfSSH_SetIORecv(context, receive);
    wolfSSH_SetIOSend(context, transmit);
    struct tcp_pcb *pcb = tcp_new();
    if (!pcb)
        goto failed;
    ip_set_option(pcb, SOF_REUSEADDR);
    if (tcp_bind(pcb, IP_ADDR_ANY, cfg.port)) {
        tcp_abort(pcb);
        goto failed;
    }
    listener = tcp_listen(pcb);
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
    if (initialized)
        wolfSSH_Cleanup();
    klog("sshd", "start", "check card layout, SSH credentials and memory");
    return 0;
}
static int retry(struct ssh_client *c, int rc)
{
    int e = rc == WS_FATAL_ERROR ? wolfSSH_get_error(c->session) : rc;
    if (e == WS_WANT_READ || e == WS_WANT_WRITE || e == WS_REKEYING || e == WS_WINDOW_FULL)
        return 1;
    problem("wolfSSH", e);
    return 0;
}

/* SSH EOF is a half-close. Drain both output pipes before reporting status. */
static void poll_pipes(struct ssh_client *c)
{
    if (c->in_len) {
        long n = pipe_end_write(c->peer, c->input, c->in_len);
        if (n > 0) {
            proc_wake_blocked();
            c->in_len -= n;
            memmove(c->input, c->input + n, c->in_len);
        } else if (n == -EPIPE_) {
            c->in_len = 0;
            c->eof = 1;
            pipe_end_close(c->peer);
        } else if (n != -EAGAIN_) {
            c->closed = 1;
            return;
        }
    }
    for (int i = 0; i < 2; i++) {
        c->stream = c->stream == 1 ? 2 : 1;
        struct pfd *end = &c->peer[c->stream];
        if (!end->type) continue;
        long n = pipe_end_read(end, c->output_buf, sizeof c->output_buf);
        if (n > 0) {
            proc_wake_blocked();
            c->out_len = n;
            return;
        }
        if (!n) pipe_end_close(end);
        else if (n != -EAGAIN_) c->closed = 1;
    }
    if (!c->peer[1].type && !c->peer[2].type && tty_session_result(c->tty) >= 0)
        c->exiting = 1;
}

static void continue_handshake(void *arg)
{
    struct ssh_client *c = arg;
    handshake_result = wolfSSH_accept(c->session);
}

static void poll_client(struct ssh_client *c, int up)
{
    if (!up || c->closed) {
        c->closed = 1;
        return;
    }
    if (c->sftp_files) {
        /* At most one protocol request per turn; keep other PTYs and PAN live. */
        if (c->exiting) {
            /* OpenSSH scp checks the SSH subsystem's exit status even after
             * all SFTP replies have succeeded. Complete EOF/exit/close and
             * drain queued bytes before releasing this connection. */
            int rc=wolfSSH_shutdown(c->session);
            int e=rc==WS_FATAL_ERROR ? wolfSSH_get_error(c->session) : rc;
            if (e==WS_SUCCESS || e==WS_CHANNEL_CLOSED || e==WS_DISCONNECT ||
                uptime_ms-c->started>=5000 || !retry(c,rc)) c->closed=1;
            return;
        }
        int rc = wolfSSH_SFTP_read(c->session);
        if (rc != WS_SUCCESS) {
            int e = rc == WS_FATAL_ERROR ? wolfSSH_get_error(c->session) : rc;
            if (e == WS_EOF) {
                c->exiting = 1;
                c->started = uptime_ms;
            } else if (e == WS_CHANNEL_CLOSED || e == WS_DISCONNECT) {
                c->closed = 1;
            } else if (!retry(c, rc)) c->closed = 1;
        }
        return;
    }
    if (c->tty < 0) {
        /* TLS and SSH share the preemptible crypto worker. Existing
           authenticated sessions keep their normal polling and data path. */
        if (https_worker_busy()) return;
        if (uptime_ms - c->started > 60000 || c->failures >= cfg.max_tries) {
            c->closed = 1;
            return;
        }
        if (!c->session && !open_session(c)) {
            c->closed = 1;
            return;
        }
        /* On resume, finish this exact call even if transport reset; only
         * the outer poll may discard the result and destroy its owner. */
        /* wolfSSH explicitly requested fresh input. Do not enter the
         * worker or scrub its stack just to repeat the same idle read. */
        if (c != handshake && c->want_rx && !c->used)
            return;
        c->want_rx = 0;
        int complete = c == handshake || proc_ssh_step(continue_handshake, c);
        if (!complete) {
            handshake = c;
            return;
        }
        handshake = NULL;
        int rc = handshake_result;
        if (rc == WS_SFTP_COMPLETE) {
            c->sftp_files = sftp_files_new();
            if (!c->sftp_files ||
                wolfSSH_SetFilesystemHandle(c->session,c->sftp_files) != WS_SUCCESS ||
                wolfSSH_SFTP_SetDefaultPath(c->session,"/sd") != WS_SUCCESS) {
                c->closed = 1;
                return;
            }
            klog("sshd", "root", "sftp");
            return;
        }
        if (rc != WS_SUCCESS) {
            int error = rc == WS_FATAL_ERROR ? wolfSSH_get_error(c->session) : rc;
            c->want_rx = error == WS_WANT_READ;
            if (!retry(c, rc))
                c->closed = 1;
            return;
        }
        WS_SessionType type = wolfSSH_GetSessionType(c->session);
        c->exec = type == WOLFSSH_SESSION_EXEC;
        c->pipes = c->exec && !wolfSSH_ChannelIsPty(wolfSSH_ChannelNext(c->session, NULL));
        if (!c->exec && type != WOLFSSH_SESSION_SHELL && type != WOLFSSH_SESSION_TERMINAL) {
            c->closed = 1;
            return;
        }
        int pid = c->exec ? tty_session_exec(wolfSSH_GetSessionCommand(c->session),
                                             c->pipes ? c->peer : NULL) : tty_session_open();
        if (pid <= 0) {
            c->closed = 1;
            return;
        }
        c->tty = tty_session_lookup(pid);
        if (c->tty < 0 || resize(c->session, c->cols, c->rows, 0, 0, c)) {
            c->closed = 1;
            return;
        }
        klog("sshd", "root", c->exec ? "exec" : "login");
    }
    if (c->out_len) {
        int n = c->stream == 2 ?
            wolfSSH_extended_data_send(c->session, c->output_buf, c->out_len) :
            wolfSSH_stream_send(c->session, c->output_buf, c->out_len);
        if (n <= 0) {
            if (!retry(c, n))
                c->closed = 1;
            return;
        }
        if ((unsigned)n > c->out_len) {
            c->closed = 1;
            return;
        }
        c->out_len -= n;
        memmove(c->output_buf, c->output_buf + n, c->out_len);
        if (c->out_len)
            return;
    }
    if (c->exiting) {
        if (c->exec) {
            int rc = wolfSSH_stream_exit(c->session, tty_session_result(c->tty));
            if (rc != WS_SUCCESS && retry(c, rc)) return;
        } else wolfSSH_shutdown(c->session);
        c->closed = 1;
        return;
    }
    /* After WANT_READ, the TCP receive queue is our readiness signal.
     * Continue draining buffered wolfSSH data until that point. */
    if (!c->in_len && !c->eof && (!c->want_rx || c->used)) {
        c->want_rx = 0;
        int n = wolfSSH_stream_read(c->session, c->input, sizeof c->input);
        if (n > 0)
            c->in_len = n;
        else if (c->exec && (!n || n == WS_EOF ||
                 (n == WS_FATAL_ERROR && wolfSSH_get_error(c->session) == WS_EOF))) {
            c->eof = 1;
            if (c->pipes) {
                pipe_end_close(c->peer);
                proc_wake_blocked();
            }
        } else if (!retry(c, n)) {
            c->closed = 1;
            return;
        } else {
            c->want_rx = (n == WS_FATAL_ERROR ? wolfSSH_get_error(c->session) : n) == WS_WANT_READ;
        }
    }
    if (c->pipes) {
        poll_pipes(c);
        return;
    }
    unsigned consumed = c->in_len;
    int n = tty_master_io(c->tty, c->input, &consumed, c->output_buf,
                          sizeof c->output_buf, &c->exiting);
    if (n < 0 || consumed > c->in_len) {
        c->closed = 1;
        return;
    }
    c->out_len = n;
    c->in_len -= consumed;
    if (consumed && c->in_len)
        memmove(c->input, c->input + consumed, c->in_len);
}
static void close_client(struct ssh_client *c)
{
    if (c->tty >= 0)
        tty_session_close(c->tty);
    for (int i = 0; i < 3; i++) pipe_end_close(&c->peer[i]);
    c->tty = -1;
    wolfSSH_free(c->session);
    /* wolfSSH releases its open SFTP handles through the VFS callbacks first. */
    sftp_files_free(c->sftp_files);
    while (c->first) {
        struct rx_block *b = c->first;
        c->first = b->next;
        free(b);
    }
    if (c->pcb) {
        tcp_arg(c->pcb, NULL);
        tcp_recv(c->pcb, NULL);
        tcp_err(c->pcb, NULL);
        if (tcp_close(c->pcb) != ERR_OK)
            tcp_abort(c->pcb);
        c->pcb = NULL;
    }
    free(c);
    klog("sshd", "session", "closed");
}
static int sshd_power(int on);

static void ssh_poll(int up)
{
    if (handshake) {
        if (!up || stop_pending)
            handshake->closed = 1;
        if (!proc_ssh_step(NULL, NULL))
            return;
        /* Consume the result only after ownership has returned. A link
         * close or service stop may have arrived while the call was paused. */
        struct ssh_client *finished = handshake;
        poll_client(finished, up);
        handshake = NULL;
        return;
    }
    if (stop_pending) {
        sshd_power(0);
        return;
    }
    struct ssh_client **link = &clients;
    while (*link) {
        struct ssh_client *c = *link;
        poll_client(c, up);
        if (handshake)
            return;
        if (c->closed) {
            *link = c->next;
            close_client(c);
        } else {
            link = &c->next;
        }
    }
}

/* Called outside callbacks and traps. Keep DHCP, PAN and unrelated sockets. */
static enum service_state sshd_state(void)
{
    return listener ? SERVICE_ON : SERVICE_OFF;
}

static int sshd_power(int on)
{
    if (on)
        return listener || ssh_start();
    if (handshake) {
        stop_pending = 1;
        return 1;
    }
    stop_pending = 0;
    if (listener) {
        tcp_accept(listener, NULL);
        tcp_close(listener);
        listener = NULL;
    }
    while (clients) {
        struct ssh_client *c = clients;
        clients = c->next;
        if (c->pcb) {
            tcp_err(c->pcb, NULL);
            tcp_abort(c->pcb);
            c->pcb = NULL;
        }
        close_client(c);
    }
    if (context) {
        wolfSSH_CTX_free(context);
        context = NULL;
        wolfSSH_Cleanup();
    }
    crypto_wipe(password, sizeof password);
    return 1;
}

struct service sshd_service = {
    .name = "sshd", .state = sshd_state, .power = sshd_power,
    .detail = ssh_info, .poll = ssh_poll,
};
unsigned ssh_listener_port(void) { return listener ? cfg.port : 0; }
