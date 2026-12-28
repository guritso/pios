#include "pios/memory.h"
#include "pan.h"
#include "pan_repo.h"
#include "crypto/monocypher.h"
#include "lwip/apps/http_client.h"
#include "pios.h"
#include "pios/net.h"
#include "pios/pkg.h"
#include "pios/pkg_config.h"
#include "pios/proc.h"
#include "pios/repo.h"
#include "pios/storage.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    PAN_REPO_MAX_INDEX = 262144u,
    PAN_REPO_IDLE_MS = 30000u,
    PAN_REPO_SLICES = 4,
};

enum chunk_state {
    CHUNK_PLAIN,
    CHUNK_SIZE,
    CHUNK_EXT,
    CHUNK_SIZE_LF,
    CHUNK_DATA,
    CHUNK_CR,
    CHUNK_LF,
    CHUNK_TRAILER,
    CHUNK_TRAILER_LF,
    CHUNK_END,
    CHUNK_INVALID
};

struct pan_repo_job {
    int active;
    int ready;
    int is_index;
    uint32_t seq;
    char ticket[9];
    char host[96];
    uint16_t port;
    char uri[128];
    uint32_t id;
    uint32_t progress;
    unsigned expected_size;
    unsigned max_size;
    unsigned content_length;
    int headers_ok;
    int staged;
    int write_failed;
    struct altcp_pcb *pcb;
    struct pbuf *pending;
    unsigned used;
    uint8_t fragment[PKG_FRAGMENT];
    httpc_result_t http_result;
    u32_t http_status;
    enum chunk_state chunk;
    unsigned chunk_rem;
    unsigned chunk_digits;
    unsigned trailer_size;
    int trailer_text;
    uint8_t *buf;
    unsigned size;
    unsigned cap;
    int overflow;
    uint8_t expected_digest[32];
};

static struct pan_repo_job job;
static uint32_t job_seq;

static void trim_ws(char *s)
{
    size_t n = strlen(s);
    while (n && (s[n - 1] == '\r' || s[n - 1] == '\n' || s[n - 1] == ' ' || s[n - 1] == '\t'))
        s[--n] = 0;
    while (n > 1 && s[n - 1] == '/')
        s[--n] = 0;
}

/* Returns 1 when an override URL was loaded from microSD config, 0 otherwise. */
static int load_override_url(char *out, size_t cap)
{
    out[0] = 0;
    const char *paths[] = {"1:" PIOS_PKG_CONF, "1:" PIOS_PKG_PREV, "1:/PKG.CONF", "1:/REPO.URL"};
    for (unsigned i = 0; i < sizeof paths / sizeof paths[0]; ++i) {
        FIL f;
        if (!f_open(&f, paths[i], FA_READ)) {
            char line[160];
            UINT br = 0;
            FRESULT fr = f_read(&f, line, sizeof line - 1, &br);
            f_close(&f);
            if (!fr && br) {
                line[br] = 0;
                char *p = line;
                while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
                    p++;
                for (char *nl = p; *nl; ++nl)
                    if (*nl == '\r' || *nl == '\n') { *nl = 0; break; }
                if (!strncmp(p, "url=", 4))
                    p += 4;
                while (*p == ' ' || *p == '\t')
                    p++;
                trim_ws(p);
                if (!strncmp(p, "http://", 7) && strlen(p) < cap) {
                    strcpy(out, p);
                    return 1;
                }
            }
        }
    }
    return 0;
}

static int parse_http_url(const char *url, char *host, size_t hcap, uint16_t *port, char *uri, size_t ucap)
{
    if (strncmp(url, "http://", 7))
        return -1;
    const char *p = url + 7;
    const char *slash = strchr(p, '/');
    size_t hlen = slash ? (size_t)(slash - p) : strlen(p);
    if (!hlen || hlen >= hcap)
        return -1;
    char hostport[128];
    if (hlen >= sizeof hostport)
        return -1;
    memcpy(hostport, p, hlen);
    hostport[hlen] = 0;

    unsigned prt = 80;
    char *colon = strchr(hostport, ':');
    if (colon) {
        *colon++ = 0;
        if (!*colon)
            return -1;
        prt = 0;
        for (char *c = colon; *c; ++c) {
            if (*c < '0' || *c > '9' || prt > 6553)
                return -1;
            prt = prt * 10 + (unsigned)(*c - '0');
        }
        if (!prt || prt > 65535)
            return -1;
    }
    if (!hostport[0] || strlen(hostport) >= hcap)
        return -1;
    strcpy(host, hostport);
    *port = (uint16_t)prt;

    if (slash) {
        size_t ulen = strlen(slash);
        if (ulen >= ucap)
            return -1;
        strcpy(uri, slash);
    } else {
        if (ucap < 2)
            return -1;
        strcpy(uri, "/");
    }
    return 0;
}

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static int decode_hex32(const char *s, uint8_t out[32])
{
    for (unsigned i = 0; i < 32; ++i) {
        int hi = hex_nibble(s[i * 2]);
        int lo = hex_nibble(s[i * 2 + 1]);
        if (hi < 0 || lo < 0)
            return -1;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return 0;
}

static void hex_digest(const uint8_t d[32], char out[65])
{
    static const char hx[] = "0123456789abcdef";
    for (unsigned i = 0; i < 32; ++i) {
        out[i * 2] = hx[d[i] >> 4];
        out[i * 2 + 1] = hx[d[i] & 0xf];
    }
    out[64] = 0;
}

static void job_reset(void)
{
    struct altcp_pcb *pcb = job.pcb;
    if (job.pending)
        pbuf_free(job.pending);
    free(job.buf);
    memset(&job, 0, sizeof job);
    /* Clearing the generation first keeps the synchronous err callback
     * from reviving a cancelled request. */
    if (pcb)
        altcp_abort(pcb);
}

static void fail_job(const char *wire_code, const char *detail)
{
    char pkt[64], reply[MSG];
    snprintf(pkt, sizeof pkt, "%s %s", job.ticket, wire_code);
    job_reset();
    net_complete(pkt, reply, 1);
    if (detail)
        klog("pkg", "http", detail);
}

static int flush_stage(void)
{
    if (!job.used) return 0;
    char reply[MSG];
    net_fragment(job.id, job.size - job.used, job.fragment, job.used, reply);
    if (strncmp(reply, "ack ", 4)) {
        /* net_fragment has already finalized the failed (or stale) ticket. */
        job.write_failed = 1;
        return -1;
    }
    job.used = 0;
    return 0;
}

static int job_append(const uint8_t *src, unsigned len)
{
    if (len > job.max_size || job.size > job.max_size - len) {
        job.overflow = 1;
        return -1;
    }
    if (job.is_index) {
        unsigned need = job.size + len;
        if (need > job.cap) {
            unsigned cap = job.cap ? job.cap * 2 : 4096u;
            if (cap < need) cap = need;
            if (cap > job.max_size) cap = job.max_size;
            uint8_t *next = krealloc(MEM_PKG, job.buf, cap);
            if (!next) { job.overflow = 1; return -1; }
            job.buf = next;
            job.cap = cap;
        }
        memcpy(job.buf + job.size, src, len);
        job.size = need;
        return 0;
    }
    while (len) {
        unsigned n = PKG_FRAGMENT - job.used;
        if (n > len) n = len;
        memcpy(job.fragment + job.used, src, n);
        job.used += n;
        job.size += n;
        src += n;
        len -= n;
        if (job.used == PKG_FRAGMENT && flush_stage()) return -1;
    }
    return 0;
}

static void feed_chunked(const uint8_t *src, unsigned len)
{
    unsigned i = 0;
    while (i < len && job.chunk != CHUNK_INVALID) {
        uint8_t c = src[i++];
        switch (job.chunk) {
        case CHUNK_SIZE:
            if (job.chunk_digits && c == ';') {
                job.chunk = CHUNK_EXT;
                break;
            }
            if (job.chunk_digits && c == '\r') {
                job.chunk = CHUNK_SIZE_LF;
                break;
            }
            if (c >= '0' && c <= '9') c -= '0';
            else if (c >= 'a' && c <= 'f') c = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') c = c - 'A' + 10;
            else { job.chunk = CHUNK_INVALID; break; }
            if (++job.chunk_digits > 8) { job.chunk = CHUNK_INVALID; break; }
            job.chunk_rem = (job.chunk_rem << 4) | c;
            break;
        case CHUNK_EXT:
            if (c == '\r') job.chunk = CHUNK_SIZE_LF;
            else if (c == '\n' || ++job.trailer_size > 8192u) job.chunk = CHUNK_INVALID;
            break;
        case CHUNK_SIZE_LF:
            if (c != '\n' || job.chunk_rem > job.max_size - job.size) {
                job.chunk = CHUNK_INVALID;
                break;
            }
            job.trailer_size = 0;
            job.chunk = job.chunk_rem ? CHUNK_DATA : CHUNK_TRAILER;
            break;
        case CHUNK_DATA: {
            --i;
            unsigned n = len - i;
            if (n > job.chunk_rem) n = job.chunk_rem;
            if (job_append(src + i, n)) return;
            i += n;
            job.chunk_rem -= n;
            if (!job.chunk_rem) job.chunk = CHUNK_CR;
            break;
        }
        case CHUNK_CR:
            job.chunk = c == '\r' ? CHUNK_LF : CHUNK_INVALID;
            break;
        case CHUNK_LF:
            job.chunk = c == '\n' ? CHUNK_SIZE : CHUNK_INVALID;
            job.chunk_digits = 0;
            break;
        case CHUNK_TRAILER:
            if (++job.trailer_size > 8192u || c == '\n') job.chunk = CHUNK_INVALID;
            else if (c == '\r') job.chunk = CHUNK_TRAILER_LF;
            else job.trailer_text = 1;
            break;
        case CHUNK_TRAILER_LF:
            if (c != '\n') job.chunk = CHUNK_INVALID;
            else job.chunk = job.trailer_text ? CHUNK_TRAILER : CHUNK_END;
            job.trailer_text = 0;
            break;
        case CHUNK_END: case CHUNK_PLAIN: case CHUNK_INVALID:
            job.chunk = CHUNK_INVALID;
            break;
        }
    }
}

static err_t on_headers(httpc_state_t *conn, void *arg, struct pbuf *p, u16_t len, u32_t content_len)
{
    (void)conn;
    if (!job.active || (uint32_t)(uintptr_t)arg != job.seq)
        return ERR_ABRT;
    char status[12];
    /* httpc already parsed the status line; avoid any FAT writes for errors. */
    if (len < sizeof status ||
        pbuf_copy_partial(p, status, sizeof status, 0) != sizeof status ||
        memcmp(status + 9, "200", 3))
        return ERR_VAL;
    job.progress = uptime_ms;
    job.chunk = CHUNK_PLAIN;
    job.content_length = UINT32_MAX;
    for (unsigned pos = 0; pos < len;) {
        char line[64];
        unsigned used = 0;
        int truncated = 0;
        while (pos < len) {
            unsigned char c = pbuf_get_at(p, pos++);
            if (c == '\n') break;
            if (c != '\r') {
                if (used < sizeof line - 1)
                    line[used++] = (char)((c >= 'A' && c <= 'Z') ? c + 32 : c);
                else truncated = 1;
            }
        }
        while (used && (line[used - 1] == ' ' || line[used - 1] == '\t')) --used;
        line[used] = 0;
        if (!strncmp(line, "transfer-encoding:", 18)) {
            char *v = line + 18;
            while (*v == ' ' || *v == '\t') v++;
            if (truncated || strcmp(v, "chunked") || job.chunk != CHUNK_PLAIN) {
                job.chunk = CHUNK_INVALID;
                return ERR_VAL;
            }
            job.chunk = CHUNK_SIZE;
        } else if (!strncmp(line, "content-length:", 15)) {
            char *v = line + 15;
            while (*v == ' ' || *v == '\t') v++;
            unsigned n = 0;
            if (truncated || !*v || job.content_length != UINT32_MAX) return ERR_VAL;
            while (*v >= '0' && *v <= '9') {
                unsigned digit = (unsigned)(*v++ - '0');
                if (n > (job.max_size - digit) / 10) {
                    job.overflow = 1;
                    return ERR_VAL;
                }
                n = n * 10 + digit;
            }
            if (*v) return ERR_VAL;
            job.content_length = n;
        }
    }
    if (content_len != UINT32_MAX && content_len != job.content_length)
        return ERR_VAL;
    if (job.content_length != UINT32_MAX &&
        (!job.content_length || job.chunk != CHUNK_PLAIN ||
         (!job.is_index && job.content_length != job.expected_size))) {
        job.overflow = 1;
        return ERR_VAL;
    }
    job.headers_ok = 1;
    return ERR_OK;
}

static err_t on_body(void *arg, struct altcp_pcb *pcb, struct pbuf *p, err_t err)
{
    if (!p) return ERR_OK;
    if (!job.active || (uint32_t)(uintptr_t)arg != job.seq || err != ERR_OK) {
        pbuf_free(p);
        altcp_abort(pcb);
        return ERR_ABRT;
    }
    job.pcb = pcb;
    /* Own delivered pbufs without extending the receive window; the poll
     * loop grants credit after consuming the bytes in bounded slices. */
    if (job.pending) {
        if ((unsigned)job.pending->tot_len + p->tot_len > UINT16_MAX) {
            job.overflow = 1;
            pbuf_free(p);
            altcp_abort(pcb);
            return ERR_ABRT;
        }
        pbuf_cat(job.pending, p);
    } else job.pending = p;
    return ERR_OK;
}

static void on_done(void *arg, httpc_result_t result, u32_t len, u32_t status, err_t err)
{
    (void)len;
    (void)err;
    if (!job.active || (uint32_t)(uintptr_t)arg != job.seq)
        return;
    job.pcb = NULL;  /* httpc will release or close this PCB after the callback. */
    job.http_result = result;
    job.http_status = status;
    job.ready = 1;
}

static int start_stage(void)
{
    char hex[65], pkt[128], reply[MSG];
    hex_digest(job.expected_digest, hex);
    snprintf(pkt, sizeof pkt, "%s begin %u %s", job.ticket, job.expected_size, hex);
    net_complete(pkt, reply, 1);
    if (strcmp(reply, "OK")) {
        klog("pkg", "begin", reply);
        job_reset();
        return -1;
    }
    job.staged = 1;
    return 0;
}

static void consume_body(void)
{
    unsigned credited = 0;
    for (unsigned i = 0; i < PAN_REPO_SLICES && job.pending; i++) {
        uint8_t raw[PKG_FRAGMENT];
        unsigned n = pbuf_copy_partial(job.pending, raw, sizeof raw, 0);
        if (!n) break;
        if (job.chunk == CHUNK_PLAIN) job_append(raw, n);
        else feed_chunked(raw, n);
        job.pending = pbuf_free_header(job.pending, n);
        credited += n;
        if (job.write_failed || job.overflow || job.chunk == CHUNK_INVALID) break;
    }
    if (!job.is_index && !job.write_failed && !job.overflow && job.chunk != CHUNK_INVALID)
        flush_stage();
    if (credited && !job.write_failed && !job.overflow && job.chunk != CHUNK_INVALID) {
        job.progress = uptime_ms;
        net_touch(job.ticket);
        if (job.pcb) altcp_recved(job.pcb, credited);
    }
}

static void commit_downloaded_job(void)
{
    if (job.overflow || job.chunk == CHUNK_INVALID) {
        fail_job("invalid", job.overflow ? "overflow" : "bad chunked");
        return;
    }
    if (job.http_result != HTTPC_RESULT_OK || job.http_status != 200 || !job.headers_ok) {
        const char *wire = job.http_status == 404 ? "not-found"
                         : (job.http_status == 401 || job.http_status == 403) ? "denied"
                         : "io-error";
        char detail[32];
        snprintf(detail, sizeof detail, "HTTP %u res %d", (unsigned)job.http_status, (int)job.http_result);
        fail_job(wire, detail);
        return;
    }

    if (!job.size || (job.chunk != CHUNK_PLAIN && job.chunk != CHUNK_END) ||
        (job.content_length != UINT32_MAX && job.size != job.content_length) ||
        (!job.is_index && (!job.staged || job.size != job.expected_size))) {
        fail_job("invalid", "incomplete body");
        return;
    }
    char pkt[128], reply[MSG];
    if (!job.is_index) {
        snprintf(pkt, sizeof pkt, "%s end", job.ticket);
        net_complete(pkt, reply, 1);
        if (strcmp(reply, "OK")) klog("pkg", "end", reply);
        job_reset();
        return;
    }

    /* Catalogs still use the bounded RAM path and the existing signature and
     * serial checks. Only package bodies stream to the installation stage. */
    uint8_t digest[32];
    crypto_blake2b(digest, sizeof digest, job.buf, job.size);
    char hex[65];
    hex_digest(digest, hex);

    snprintf(pkt, sizeof pkt, "%s begin %u %s", job.ticket, job.size, hex);
    net_complete(pkt, reply, 1);
    if (strcmp(reply, "OK") != 0) {
        klog("pkg", "begin", reply);
        job_reset();
        return;
    }

    unsigned off = 0;
    while (off < job.size) {
        unsigned chunk = job.size - off;
        if (chunk > PKG_FRAGMENT)
            chunk = PKG_FRAGMENT;
        net_fragment(job.id, off, job.buf + off, chunk, reply);
        if (strncmp(reply, "ack ", 4) != 0) {
            klog("pkg", "part", reply);
            job_reset();
            return;
        }
        off += chunk;
    }

    /* Release HTTP buffer before validation/publishing runs on ARM. */
    free(job.buf);
    job.buf = NULL;
    job.size = job.cap = 0;

    snprintf(pkt, sizeof pkt, "%s end", job.ticket);
    net_complete(pkt, reply, 1);
    if (strcmp(reply, "OK") != 0)
        klog("pkg", "end", reply);
    job_reset();
}

void pan_repo_tick(int up)
{
    if (!up) {
        if (job.active) fail_job("io-error", "link down");
        return;
    }
    if (job.active) {
        if (!net_ticket_pending(job.ticket)) {
            job_reset();
            return;
        }
        if (job.ready && job.http_result != HTTPC_RESULT_OK) {
            commit_downloaded_job();
            return;
        }
        if (job.pending && job.headers_ok) {
            if (!job.is_index && !job.staged && start_stage()) return;
            consume_body();
            if (job.is_index && !job.write_failed)
                net_pkg_bytes(job.id, job.size, job.content_length == UINT32_MAX ? 0 : job.content_length);
        }
        if (job.write_failed) job_reset();
        else if (job.overflow || job.chunk == CHUNK_INVALID || (job.ready && !job.pending))
            commit_downloaded_job();
        else if (uptime_ms - job.progress >= PAN_REPO_IDLE_MS)
            fail_job("io-error", "idle timeout");
        return;
    }

    char req[MSG];
    req[0] = 0;
    net_poll(req, 1);
    if (strlen(req) < 10 || req[8] != ' ')
        return;

    job_reset();
    memcpy(job.ticket, req, 8);
    job.ticket[8] = 0;
    if (!++job_seq)
        job_seq++;
    job.seq = job_seq;
    job.progress = uptime_ms;
    for (unsigned i = 0; i < 8; i++)
        job.id = (job.id << 4) | (unsigned)hex_nibble(job.ticket[i]);

    const char *payload = req + 9;
    if (strncmp(payload, "GET http://", 11) != 0) {
        fail_job("invalid", "bad request");
        return;
    }

    const char *url = payload + 4;
    size_t ulen = strlen(url);
    const char *suffix = NULL;
    if (ulen >= 10 && !strcmp(url + ulen - 10, "/index.bin")) {
        job.is_index = 1;
        suffix = "/index.bin";
        job.max_size = PAN_REPO_MAX_INDEX;
    } else if (ulen >= 74 && (!strcmp(url + ulen - 4, ".elf") || !strcmp(url + ulen - 4, ".pab")) &&
               !strncmp(url + ulen - 74, "/pool/", 6)) {
        job.is_index = 0;
        suffix = url + ulen - 74;
        if (decode_hex32(suffix + 6, job.expected_digest) != 0) {
            fail_job("invalid", "bad digest");
            return;
        }
        job.expected_size = net_package_size(job.id);
        if (!job.expected_size || job.expected_size > repo_limit()) {
            fail_job("invalid", "signed size");
            return;
        }
        job.max_size = job.expected_size;
    } else {
        fail_job("invalid", "bad path");
        return;
    }

    char full[MSG];
    char override_base[128];
    if (load_override_url(override_base, sizeof override_base)) {
        if (snprintf(full, sizeof full, "%s%s", override_base, suffix) >= (int)sizeof full) {
            fail_job("invalid", "url too long");
            return;
        }
    } else {
        if (ulen >= sizeof full) {
            fail_job("invalid", "url too long");
            return;
        }
        strcpy(full, url);
    }

    if (parse_http_url(full, job.host, sizeof job.host, &job.port, job.uri, sizeof job.uri) != 0) {
        fail_job("invalid", "url parse");
        return;
    }

    static const httpc_connection_t cfg = {
        .headers_done_fn = on_headers,
        .result_fn = on_done,
    };
    net_pkg_connect(job.id, full);
    job.active = 1;
    job.chunk = CHUNK_PLAIN;
    if (httpc_get_file_dns(job.host, job.port, job.uri, &cfg, on_body, (void *)(uintptr_t)job.seq, NULL) != ERR_OK)
        fail_job("io-error", "http start");
}
