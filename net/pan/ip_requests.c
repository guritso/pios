#include "lwip/apps/http_client.h"
#include "lwip/dns.h"
#include "lwip/icmp.h"
#include "lwip/inet_chksum.h"
#include "lwip/netif.h"
#include "lwip/raw.h"
#include "lwip/sys.h"
#include "lwip/tcp.h"
#include "pan.h"
#include "pios/net.h"
#include "https.h"
#include "https_http.h"
#include <stdio.h>
#include <string.h>

extern err_t cm4_resolve(const char *,ip_addr_t *,dns_found_callback,void *);
enum {
    PING_TIMEOUT_MS = 5000u,
    GET_IDLE_MS = 15000u,
    SPD_IDLE_MS = 20000u,
    STREAM_MAX_MS = 1800000u,
    SPD_PROG_MS = 200u,
};

static struct raw_pcb *icmp;
static char ticket[9];
static uint32_t begun, last_rx, sequence, tag;
static ip_addr_t target;
static int active; /* 0=idle, 1=ping DNS, 2=ping ICMP, 3=http get, 4=http speedtest, 5=echo RPC, 6=https get */

static void finish(const char *body)
{
    char text[128], reply[MSG];
    snprintf(text, sizeof text, "%s %s", ticket, body);
    active = 0;
    net_complete(text, reply, 0);
}

static unsigned rate_bps(unsigned bytes, unsigned ms)
{
    if (!ms) return 0;
    if (bytes <= 4294967u) return bytes * 1000u / ms;
    unsigned q = bytes / ms, rem = bytes % ms;
    return q * 1000u + (rem <= 4294967u ? rem * 1000u / ms : rem / (ms / 1000u));
}

static int starts_with_ci(const char *s, const char *prefix)
{
    while (*prefix) {
        unsigned char a = (unsigned char)*s++;
        unsigned char b = (unsigned char)*prefix++;
        if (a >= 'A' && a <= 'Z') a += 32;
        if (b >= 'A' && b <= 'Z') b += 32;
        if (a != b) return 0;
    }
    return 1;
}

static int parse_url(char *url, char **out_host, unsigned *out_port,
                     char *uri, size_t uri_cap, const char **err)
{
    int secure = !strncmp(url, "https://", 8);
    if (!secure && strncmp(url, "http://", 7)) {
        *err = "Use http(s)://HOST[:PORT]/PATH";
        return -1;
    }
    char *host = url + (secure ? 8 : 7);
    char *hash = strchr(host, '#');
    if (hash) *hash = 0;
    char *slash = strchr(host, '/');
    char *query = strchr(host, '?');
    if (slash && (!query || slash < query)) {
        if (strlen(slash) >= uri_cap) {
            *err = "URL too long";
            return -1;
        }
        strcpy(uri, slash);
        *slash = 0;
    } else if (query) {
        if (strlen(query) + 1 >= uri_cap) {
            *err = "URL too long";
            return -1;
        }
        uri[0] = '/';
        strcpy(uri + 1, query);
        *query = 0;
    } else {
        if (uri_cap < 2) {
            *err = "URL too long";
            return -1;
        }
        uri[0] = '/';
        uri[1] = 0;
    }
    unsigned port = secure ? 443 : 80;
    char *sep = strchr(host, ':');
    if (sep) {
        *sep++ = 0;
        if (!*sep) {
            *err = "EINVAL";
            return -1;
        }
        port = 0;
        while (*sep) {
            if (*sep < '0' || *sep > '9' || port > 6553) {
                *err = "EINVAL";
                return -1;
            }
            port = port * 10 + (unsigned)(*sep++ - '0');
        }
    }
    if (!*host || !port || port > 65535) {
        *err = "EINVAL";
        return -1;
    }
    *out_host = host;
    *out_port = port;
    return 0;
}

/* ---- HTTP GET preview (96-byte body) ---- */

static char body[97];
static unsigned filled;
/* lwIP's http_client exposes HTTP/1.1 chunk framing to the body callback. */
static enum { PLAIN, SIZE, EXTENSION, SIZE_LF, DATA, CR, LF, END, INVALID } chunk;
static unsigned remaining, digits;

static err_t headers(httpc_state_t *conn, void *ctx, struct pbuf *p, u16_t len, u32_t content_len)
{
    (void)conn;
    (void)content_len;
    if (active != 3 || (uintptr_t)ctx != sequence)
        return ERR_ABRT;
    last_rx = uptime_ms;
    net_touch(ticket);
    chunk = PLAIN;
    for (unsigned pos = 0; pos < len;) {
        char line[64];
        unsigned used = 0;
        while (pos < len) {
            unsigned char c = pbuf_get_at(p, pos++);
            if (c == '\n')
                break;
            if (c != '\r' && used < sizeof line - 1)
                line[used++] = (c >= 'A' && c <= 'Z') ? c + 32 : c;
        }
        line[used] = 0;
        if (!strncmp(line, "transfer-encoding:", 18)) {
            char *v = line + 18;
            while (*v == ' ' || *v == '\t')
                v++;
            if (strcmp(v, "chunked"))
                return ERR_VAL;
            chunk = SIZE;
            remaining = digits = 0;
        }
    }
    return ERR_OK;
}

static void preview_byte(unsigned char c)
{
    switch (chunk) {
    case SIZE:
        if (digits && c == ';') {
            chunk = EXTENSION;
            break;
        }
        if (digits && c == '\r') {
            chunk = SIZE_LF;
            break;
        }
        if (c >= '0' && c <= '9')
            c -= '0';
        else if (c >= 'a' && c <= 'f')
            c -= ('a' - 10);
        else if (c >= 'A' && c <= 'F')
            c -= ('A' - 10);
        else {
            chunk = INVALID;
            break;
        }
        if (++digits > 8) {
            chunk = INVALID;
            break;
        }
        remaining = (remaining << 4) | c;
        break;
    case EXTENSION:
        if (c == '\r')
            chunk = SIZE_LF;
        break;
    case SIZE_LF:
        chunk = c != '\n' ? INVALID : remaining ? DATA : END;
        break;
    case DATA:
    case PLAIN:
        body[filled++] = (c >= 32 && c <= 126) ? c : ' ';
        if (chunk == DATA && !--remaining)
            chunk = CR;
        break;
    case CR:
        chunk = c == '\r' ? LF : INVALID;
        break;
    case LF:
        chunk = c == '\n' ? SIZE : INVALID;
        digits = 0;
        break;
    case END:
    case INVALID:
        break;
    }
}

static err_t http_body(void *ctx, struct altcp_pcb *pcb, struct pbuf *p, err_t err)
{
    if (!p)
        return ERR_OK;
    if (active != 3 || (uintptr_t)ctx != sequence) {
        pbuf_free(p);
        return ERR_ABRT;
    }
    last_rx = uptime_ms;
    net_touch(ticket);
    for (struct pbuf *q = p; q && filled < 96; q = q->next)
        for (unsigned i = 0; i < q->len && filled < 96; i++)
            preview_byte(((uint8_t *)q->payload)[i]);
    altcp_recved(pcb, p->tot_len);
    pbuf_free(p);
    return err;
}

static void http_done(void *ctx, httpc_result_t result, u32_t len, u32_t status, err_t err)
{
    (void)len;
    if (active != 3 || (uintptr_t)ctx != sequence)
        return;
    body[filled] = 0;
    if (result != HTTPC_RESULT_OK || status != 200 || !filled || chunk == INVALID)
        snprintf(body, sizeof body, "HTTP %u result=%d err=%d", (unsigned)status, result, err);
    finish(body);
}

static struct https_http https_response;
static char https_request[PROC_PATH + 220];
static unsigned https_sent, https_len, https_ready;

static void https_done(const char *error)
{
    char result[97];
    if(error)snprintf(result,sizeof result,"%s",error);
    else if(https_response.status==200&&https_response.filled)snprintf(result,sizeof result,"%s",https_response.preview);
    else snprintf(result,sizeof result,"HTTPS %u",https_response.status);
    tls_stream_close();finish(result);
}

static void https_get(const char *host,unsigned port,const char *uri)
{
    int n;
    if(port==443)n=snprintf(https_request,sizeof https_request,"GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: PiOS/1.0\r\nAccept-Encoding: identity\r\nConnection: close\r\n\r\n",uri,host);
    else n=snprintf(https_request,sizeof https_request,"GET %s HTTP/1.1\r\nHost: %s:%u\r\nUser-Agent: PiOS/1.0\r\nAccept-Encoding: identity\r\nConnection: close\r\n\r\n",uri,host,port);
    if(n<=0||n>=(int)sizeof https_request){finish("HTTPS request too long");return;}
    int rc=tls_stream_start(host,port);
    if(rc){finish(rc==-EBUSY_?"HTTPS previous request closing":"HTTPS invalid host");return;}
    memset(&https_response,0,sizeof https_response);
    https_sent=https_ready=0;https_len=n;last_rx=begun=uptime_ms;active=6;
}

static void https_get_poll(void)
{
    int rc=tls_stream_status();
    if(rc<0){https_done(tls_stream_error());return;}
    if(!rc){net_touch(ticket);return;}
    if(!https_ready){https_ready=1;last_rx=uptime_ms;}
    if(https_sent<https_len){
        rc=tls_stream_write(https_request+https_sent,https_len-https_sent);
        if(rc>0){https_sent+=rc;last_rx=uptime_ms;net_touch(ticket);}
        else if(rc!=-EAGAIN_){https_done(tls_stream_error());return;}
    }else{
        uint8_t buf[512];rc=tls_stream_read(buf,sizeof buf);
        if(rc>0){last_rx=uptime_ms;net_touch(ticket);rc=hh_feed(&https_response,buf,rc);
            if(rc)https_done(rc<0?"HTTPS malformed HTTP response":NULL);
        }else if(!rc)https_done(hh_eof(&https_response)?NULL:"HTTPS truncated HTTP response");
        else if(rc!=-EAGAIN_)https_done(tls_stream_error());
    }
    if(active==6&&(uptime_ms-last_rx>=GET_IDLE_MS||uptime_ms-begun>=STREAM_MAX_MS))https_done("HTTPS timeout");
}

static void http_get(char *url)
{
    static const httpc_connection_t cfg = {.headers_done_fn = headers, .result_fn = http_done};
    char *host, uri[PROC_PATH];
    unsigned port;
    const char *err = "EINVAL";
    int secure=!strncmp(url,"https://",8);
    if (parse_url(url, &host, &port, uri, sizeof uri, &err)) {
        finish(err);
        return;
    }
    if(secure){https_get(host,port,uri);return;}
    filled = 0;
    last_rx = begun = uptime_ms;
    active = 3;
    if (httpc_get_file_dns(host, port, uri, &cfg, http_body, (void *)(uintptr_t)sequence, NULL))
        finish("HTTP start failed");
}

/* ---- Streaming HTTP speedtest over raw lwIP TCP (zero file buffer) ---- */

enum spd_chunk_state {
    SC_SIZE,
    SC_EXT,
    SC_SIZE_LF,
    SC_DATA,
    SC_CR,
    SC_LF,
    SC_END,
    SC_INVALID,
};

static struct {
    struct tcp_pcb *pcb;
    uint32_t seq;
    uint32_t req_ms;
    uint32_t last_prog_ms;
    uint32_t ttfb_ms;
    unsigned status;
    unsigned content_len;
    unsigned body_bytes;
    unsigned hdr_line_len;
    unsigned crem;
    unsigned cdigits;
    uint16_t port;
    uint8_t connected;
    uint8_t hdr_seen;
    uint8_t status_line_done;
    uint8_t in_body;
    uint8_t is_chunked;
    uint8_t has_content_len;
    uint8_t body_done;
    uint8_t redirect;
    uint8_t te_err;
    enum spd_chunk_state cstate;
    char host[128];
    char uri[PROC_PATH];
    char hdr_line[160];
    char location[96];
} spd;

static err_t spd_close_pcb(int abort)
{
    struct tcp_pcb *pcb = spd.pcb;
    spd.pcb = NULL;
    if (!pcb)
        return ERR_OK;
    tcp_arg(pcb, NULL);
    tcp_recv(pcb, NULL);
    tcp_sent(pcb, NULL);
    tcp_err(pcb, NULL);
    tcp_poll(pcb, NULL, 0);
    if (abort || tcp_close(pcb) != ERR_OK) {
        tcp_abort(pcb);
        return ERR_ABRT;
    }
    return ERR_OK;
}

static void spd_abort(void)
{
    active = 0;
    spd_close_pcb(1);
}

static void spd_finish_msg(const char *err_tag, int ok)
{
    char msg[97];
    unsigned ms = uptime_ms - spd.req_ms;
    if (ok) {
        unsigned bps = rate_bps(spd.body_bytes, ms);
        unsigned kib_i = bps / 1024u;
        unsigned kib_d = ((bps % 1024u) * 10u) / 1024u;
        unsigned kbps = bps <= 536870911u
                            ? (bps * 8u) / 1000u
                            : (bps / 1000u) * 8u + ((bps % 1000u) * 8u) / 1000u;
        if (spd.hdr_seen)
            snprintf(msg, sizeof msg,
                     "HTTP %u %uB %ums\n%uB/s %u.%uKiB/s %ukbps\nttfb %ums",
                     spd.status, spd.body_bytes, ms, bps, kib_i, kib_d, kbps, spd.ttfb_ms);
        else
            snprintf(msg, sizeof msg,
                     "HTTP %u %uB %ums\n%uB/s %u.%uKiB/s %ukbps",
                     spd.status, spd.body_bytes, ms, bps, kib_i, kib_d, kbps);
    } else if (spd.body_bytes > 0) {
        unsigned bps = rate_bps(spd.body_bytes, ms);
        snprintf(msg, sizeof msg, "%s HTTP %u\n%uB %ums %uB/s",
                 err_tag, spd.status, spd.body_bytes, ms, bps);
    } else if (spd.status) {
        snprintf(msg, sizeof msg, "%s (HTTP %u)", err_tag, spd.status);
    } else {
        snprintf(msg, sizeof msg, "%s", err_tag);
    }
    finish(msg);
}

static void spd_hdr_line(void)
{
    char *line = spd.hdr_line;
    if (!spd.status_line_done) {
        spd.status_line_done = 1;
        if (starts_with_ci(line, "HTTP/")) {
            char *sp = strchr(line, ' ');
            if (sp) {
                while (*sp == ' ') sp++;
                unsigned code = 0;
                for (int i = 0; i < 3 && sp[i] >= '0' && sp[i] <= '9'; i++)
                    code = code * 10u + (unsigned)(sp[i] - '0');
                spd.status = code;
            }
        }
        return;
    }
    if (!spd.hdr_line_len) {
        spd.in_body = 1;
        if (spd.is_chunked)
            spd.has_content_len = 0;
        if (spd.status >= 300 && spd.status < 400 && spd.location[0]) {
            spd.redirect = 1;
            return;
        }
        if (spd.status == 204 || spd.status == 304 ||
            (spd.has_content_len && !spd.is_chunked && spd.content_len == 0))
            spd.body_done = 1;
        return;
    }
    if (starts_with_ci(line, "content-length:")) {
        char *v = line + 15;
        while (*v == ' ' || *v == '\t') v++;
        unsigned val = 0;
        int any = 0, ovf = 0;
        while (*v >= '0' && *v <= '9') {
            unsigned d = (unsigned)(*v++ - '0');
            if (val > 429496729u || (val == 429496729u && d > 5u)) {
                ovf = 1;
                break;
            }
            val = val * 10u + d;
            any = 1;
        }
        if (any && !ovf) {
            spd.has_content_len = 1;
            spd.content_len = val;
        }
    } else if (starts_with_ci(line, "transfer-encoding:")) {
        char *v = line + 18;
        while (*v == ' ' || *v == '\t') v++;
        size_t n = strlen(v);
        while (n && (v[n - 1] == ' ' || v[n - 1] == '\t')) v[--n] = 0;
        if (starts_with_ci(v, "chunked") && v[7] == 0) {
            spd.is_chunked = 1;
            spd.cstate = SC_SIZE;
            spd.crem = spd.cdigits = 0;
        } else {
            spd.te_err = 1;
        }
    } else if (starts_with_ci(line, "location:")) {
        char *v = line + 9;
        while (*v == ' ' || *v == '\t') v++;
        size_t n = strlen(v);
        while (n && (v[n - 1] == ' ' || v[n - 1] == '\t')) v[--n] = 0;
        snprintf(spd.location, sizeof spd.location, "%s", v);
    }
}

static void spd_consume(const uint8_t *data, unsigned len)
{
    unsigned i = 0;
    while (i < len) {
        if (!spd.in_body) {
            unsigned char c = data[i++];
            if (c == '\r')
                continue;
            if (c == '\n') {
                spd.hdr_line[spd.hdr_line_len] = 0;
                spd_hdr_line();
                spd.hdr_line_len = 0;
                if (spd.redirect || spd.te_err || spd.body_done)
                    return;
            } else if (spd.hdr_line_len < sizeof spd.hdr_line - 1) {
                spd.hdr_line[spd.hdr_line_len++] = (char)c;
            }
            continue;
        }
        if (!spd.is_chunked) {
            unsigned take = len - i;
            if (spd.has_content_len) {
                unsigned rem = spd.content_len - spd.body_bytes;
                if (take >= rem) {
                    take = rem;
                    spd.body_done = 1;
                }
            }
            spd.body_bytes += take;
            i += take;
            if (spd.body_done)
                return;
            continue;
        }
        if (spd.cstate == SC_DATA) {
            unsigned take = len - i;
            if (take > spd.crem)
                take = spd.crem;
            spd.body_bytes += take;
            spd.crem -= take;
            i += take;
            if (!spd.crem)
                spd.cstate = SC_CR;
            continue;
        }
        unsigned char c = data[i++];
        switch (spd.cstate) {
        case SC_SIZE:
            if (spd.cdigits && (c == ';' || c == ' ' || c == '\t')) {
                spd.cstate = SC_EXT;
                break;
            }
            if (spd.cdigits && c == '\r') {
                spd.cstate = SC_SIZE_LF;
                break;
            }
            if (c >= '0' && c <= '9') c -= '0';
            else if (c >= 'a' && c <= 'f') c -= ('a' - 10);
            else if (c >= 'A' && c <= 'F') c -= ('A' - 10);
            else {
                spd.cstate = SC_INVALID;
                return;
            }
            if (++spd.cdigits > 8) {
                spd.cstate = SC_INVALID;
                return;
            }
            spd.crem = (spd.crem << 4) | c;
            break;
        case SC_EXT:
            if (c == '\r')
                spd.cstate = SC_SIZE_LF;
            break;
        case SC_SIZE_LF:
            if (c != '\n') {
                spd.cstate = SC_INVALID;
                return;
            }
            spd.cstate = spd.crem ? SC_DATA : SC_END;
            if (spd.cstate == SC_END) {
                spd.body_done = 1;
                return;
            }
            break;
        case SC_CR:
            if (c != '\r') {
                spd.cstate = SC_INVALID;
                return;
            }
            spd.cstate = SC_LF;
            break;
        case SC_LF:
            if (c != '\n') {
                spd.cstate = SC_INVALID;
                return;
            }
            spd.cstate = SC_SIZE;
            spd.cdigits = 0;
            break;
        case SC_DATA:
        case SC_END:
            spd.body_done = 1;
            return;
        case SC_INVALID:
            return;
        }
    }
}

static err_t spd_recv(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err)
{
    if (active != 4 || (uintptr_t)arg != spd.seq || pcb != spd.pcb) {
        if (p) pbuf_free(p);
        return ERR_ABRT;
    }
    if (!net_ticket_pending(ticket)) {
        if (p) pbuf_free(p);
        spd_abort();
        return ERR_ABRT;
    }
    if (err != ERR_OK) {
        if (p) pbuf_free(p);
        err_t r = spd_close_pcb(1);
        spd_finish_msg("TCP error", 0);
        return r;
    }
    if (!p) {
        err_t r = spd_close_pcb(0);
        if (!spd.in_body)
            spd_finish_msg("closed before headers", 0);
        else if (spd.te_err)
            spd_finish_msg("unsupported TE", 0);
        else if (spd.is_chunked && spd.cstate != SC_END)
            spd_finish_msg("short chunked", 0);
        else if (spd.has_content_len && spd.body_bytes < spd.content_len)
            spd_finish_msg("short body", 0);
        else
            spd_finish_msg(NULL, 1);
        return r;
    }
    last_rx = uptime_ms;
    net_touch(ticket);
    if (!spd.hdr_seen) {
        spd.hdr_seen = 1;
        spd.ttfb_ms = uptime_ms - spd.req_ms;
    }
    for (struct pbuf *q = p; q; q = q->next) {
        spd_consume((const uint8_t *)q->payload, q->len);
        if (spd.redirect || spd.te_err || spd.body_done ||
            (spd.is_chunked && spd.cstate == SC_INVALID))
            break;
    }
    if (spd.redirect) {
        char msg[97];
        snprintf(msg, sizeof msg, "HTTP %u -> %s", spd.status, spd.location);
        tcp_recved(pcb, p->tot_len);
        pbuf_free(p);
        err_t r = spd_close_pcb(0);
        finish(msg);
        return r;
    }
    if (spd.te_err) {
        tcp_recved(pcb, p->tot_len);
        pbuf_free(p);
        err_t r = spd_close_pcb(0);
        spd_finish_msg("unsupported TE", 0);
        return r;
    }
    if (spd.is_chunked && spd.cstate == SC_INVALID) {
        tcp_recved(pcb, p->tot_len);
        pbuf_free(p);
        err_t r = spd_close_pcb(0);
        spd_finish_msg("bad chunk", 0);
        return r;
    }
    if (spd.body_done) {
        net_speed_progress(ticket, spd.body_bytes,
                           spd.has_content_len ? spd.content_len : 0,
                           uptime_ms - spd.req_ms);
        tcp_recved(pcb, p->tot_len);
        pbuf_free(p);
        err_t r = spd_close_pcb(0);
        spd_finish_msg(NULL, 1);
        return r;
    }
    if (spd.in_body && uptime_ms - spd.last_prog_ms >= SPD_PROG_MS) {
        spd.last_prog_ms = uptime_ms;
        net_speed_progress(ticket, spd.body_bytes,
                           spd.has_content_len ? spd.content_len : 0,
                           uptime_ms - spd.req_ms);
    }
    tcp_recved(pcb, p->tot_len);
    pbuf_free(p);
    return ERR_OK;
}

static void spd_err(void *arg, err_t err)
{
    if (active != 4 || (uintptr_t)arg != spd.seq)
        return;
    /* lwIP has already freed the PCB before invoking tcp_err. */
    spd.pcb = NULL;
    char msg[24];
    snprintf(msg, sizeof msg, "TCP err %d", (int)err);
    spd_finish_msg(msg, 0);
}

static err_t spd_poll(void *arg, struct tcp_pcb *pcb)
{
    if (active != 4 || (uintptr_t)arg != spd.seq || pcb != spd.pcb) {
        tcp_arg(pcb, NULL);
        tcp_recv(pcb, NULL);
        tcp_err(pcb, NULL);
        tcp_poll(pcb, NULL, 0);
        tcp_abort(pcb);
        return ERR_ABRT;
    }
    if (!net_ticket_pending(ticket)) {
        spd_abort();
        return ERR_ABRT;
    }
    return ERR_OK;
}

static err_t spd_connected(void *arg, struct tcp_pcb *pcb, err_t err)
{
    if (active != 4 || (uintptr_t)arg != spd.seq || pcb != spd.pcb) {
        if (pcb == spd.pcb)
            return spd_close_pcb(1);
        tcp_abort(pcb);
        return ERR_ABRT;
    }
    if (!net_ticket_pending(ticket)) {
        spd_abort();
        return ERR_ABRT;
    }
    if (err != ERR_OK) {
        err_t r = spd_close_pcb(0);
        spd_finish_msg("connect failed", 0);
        return r;
    }
    char host_hdr[140];
    if (spd.port == 80)
        snprintf(host_hdr, sizeof host_hdr, "%s", spd.host);
    else
        snprintf(host_hdr, sizeof host_hdr, "%s:%u", spd.host, (unsigned)spd.port);
    char req[416];
    int n = snprintf(req, sizeof req,
                     "GET %s HTTP/1.1\r\n"
                     "Host: %s\r\n"
                     "User-Agent: PiOS-speedtest/1.1\r\n"
                     "Accept: */*\r\n"
                     "Connection: close\r\n\r\n",
                     spd.uri, host_hdr);
    if (n <= 0 || n >= (int)sizeof req) {
        err_t r = spd_close_pcb(1);
        spd_finish_msg("request too long", 0);
        return r;
    }
    if (tcp_sndbuf(pcb) < (u16_t)n) {
        err_t r = spd_close_pcb(1);
        spd_finish_msg("ENOMEM", 0);
        return r;
    }
    spd.connected = 1;
    spd.req_ms = spd.last_prog_ms = last_rx = uptime_ms;
    net_touch(ticket);
    tcp_recv(pcb, spd_recv);
    if (tcp_write(pcb, req, (u16_t)n, TCP_WRITE_FLAG_COPY) != ERR_OK ||
        tcp_output(pcb) != ERR_OK) {
        err_t r = spd_close_pcb(1);
        spd_finish_msg("send failed", 0);
        return r;
    }
    return ERR_OK;
}

static void spd_resolved(const char *name, const ip_addr_t *ip, void *ctx)
{
    (void)name;
    if (active != 4 || (uintptr_t)ctx != spd.seq)
        return;
    if (!net_ticket_pending(ticket)) {
        active = 0;
        return;
    }
    if (!ip || ip_addr_isany(ip)) {
        spd_finish_msg("DNS failed", 0);
        return;
    }
    struct tcp_pcb *pcb = tcp_new();
    if (!pcb) {
        spd_finish_msg("ENOMEM", 0);
        return;
    }
    spd.pcb = pcb;
    tcp_arg(pcb, (void *)(uintptr_t)spd.seq);
    tcp_err(pcb, spd_err);
    tcp_poll(pcb, spd_poll, 2);
    last_rx = uptime_ms;
    net_touch(ticket);
    if (tcp_connect(pcb, ip, spd.port, spd_connected) != ERR_OK) {
        spd_close_pcb(1);
        spd_finish_msg("connect failed", 0);
    }
}

static void http_spd(char *url)
{
    if(!strncmp(url,"https://",8)){finish("HTTPS speedtest not supported");return;}
    char *host, uri[PROC_PATH];
    unsigned port;
    const char *err = "EINVAL";
    if (parse_url(url, &host, &port, uri, sizeof uri, &err)) {
        finish(err);
        return;
    }
    if (strlen(host) >= sizeof spd.host) {
        finish("URL too long");
        return;
    }
    memset(&spd, 0, sizeof spd);
    spd.seq = sequence;
    spd.port = (uint16_t)port;
    spd.req_ms = spd.last_prog_ms = last_rx = begun = uptime_ms;
    strcpy(spd.host, host);
    strcpy(spd.uri, uri);
    active = 4;
    ip_addr_t addr;
    void *ctx = (void *)(uintptr_t)spd.seq;
    err_t rc = cm4_resolve(spd.host, &addr, spd_resolved, ctx);
    if (rc == ERR_OK)
        spd_resolved(spd.host, &addr, ctx);
    else if (rc != ERR_INPROGRESS)
        spd_finish_msg("DNS failed", 0);
}

/* ---- ICMP echo ---- */

static u8_t pong(void *ctx, struct raw_pcb *pcb, struct pbuf *p, const ip_addr_t *src)
{
    (void)ctx;
    (void)pcb;
    if (active != 2 || !ip_addr_cmp(src, &target))
        return 0;
    unsigned offset = ip_current_header_tot_len();
    uint8_t packet[12];
    if (p->tot_len != offset + sizeof packet ||
        pbuf_copy_partial(p, packet, sizeof packet, offset) != sizeof packet ||
        packet[0] != ICMP_ER || packet[1] || inet_chksum(packet, sizeof packet) ||
        memcmp(packet + 4, &sequence, 4) || memcmp(packet + 8, &tag, 4))
        return 0;
    char msg[80], ip[16];
    ipaddr_ntoa_r(src, ip, sizeof ip);
    snprintf(msg, sizeof msg, "%s time=%u ms", ip, uptime_ms - begun);
    pbuf_free(p);
    finish(msg);
    return 1;
}

unsigned echo_diff;

static void send_echo(int mode, unsigned header)
{
    struct pbuf *p = pbuf_alloc(PBUF_IP, 12, PBUF_RAM);
    if (!p) {
        finish("ENOMEM");
        return;
    }
    uint8_t *data = p->payload;
    memcpy(data + 4, &sequence, 4);
    memcpy(data + 8, &tag, 4);
    if (mode == 2) {
        memcpy(data, &header, 4);
    } else {
        memset(data, 0, 4);
        data[0] = ICMP_ECHO;
        uint16_t sum = inet_chksum(data, 12);
        memcpy(data + 2, &sum, 2);
        if (mode == 1 && memcmp(data, &header, 4))
            echo_diff++;
    }
    begun = uptime_ms;
    active = 2;
    err_t rc = raw_sendto(icmp, p, &target);
    pbuf_free(p);
    if (rc)
        finish("ICMP send failed");
}

static void resolved(const char *name, const ip_addr_t *ip, void *ctx)
{
    (void)name;
    if (active != 1 || (uintptr_t)ctx != sequence)
        return;
    if (!ip || ip_addr_isany(ip)) {
        finish("DNS failed");
        return;
    }
    target = *ip;
    if (!icmp) {
        icmp = raw_new(IP_PROTO_ICMP);
        if (!icmp) {
            finish("ENOMEM");
            return;
        }
        raw_recv(icmp, pong, NULL);
    }
    tag = pan_random();
    if (echo_start(sys_now(), sequence, tag))
        active = 5;
    else
        send_echo(0, 0);
}

void ip_requests(int up)
{
    tls_stream_poll(up);
    if (!up) {
        if(active==6)tls_stream_close();
        if (active == 5) echo_cancel();
        if (active == 4)
            spd_abort();
        else
            active = 0;
        return;
    }
    if (active) {
        if (!net_ticket_pending(ticket)) {
            if(active==6)tls_stream_close();
            if (active == 5) echo_cancel();
            if (active == 4)
                spd_abort();
            else
                active = 0;
            return;
        }
        if (active == 6) {
            https_get_poll();
        } else if (active == 5) {
            unsigned header = 0;
            int mode = echo_poll(sys_now(), &header);
            if (mode) send_echo(mode, header);
        } else if (active == 4) {
            if (uptime_ms - last_rx >= SPD_IDLE_MS || uptime_ms - begun >= STREAM_MAX_MS) {
                spd_close_pcb(1);
                spd_finish_msg("timeout", 0);
            }
        } else if (active == 3) {
            if (uptime_ms - last_rx >= GET_IDLE_MS || uptime_ms - begun >= STREAM_MAX_MS)
                finish("timeout");
        } else if (uptime_ms - begun >= PING_TIMEOUT_MS) {
            finish("timeout");
        }
        return;
    }
    char req[MSG];
    net_next(req);
    if (strlen(req) < 10 || req[8] != ' ')
        return;
    memcpy(ticket, req, 8);
    ticket[8] = 0;
    char *host = req + 14;
    if (!++sequence)
        sequence++;
    last_rx = begun = uptime_ms;
    if (!strncmp(req + 9, "spd:", 4)) {
        http_spd(req + 13);
        return;
    }
    if (!strncmp(req + 9, "get:", 4)) {
        http_get(req + 13);
        return;
    }
    if (strncmp(req + 9, "ping:", 5)) {
        finish("ENOSYS");
        return;
    }
    active = 1;
    void *ctx = (void *)(uintptr_t)sequence;
    if (!strcmp(host, "gateway"))
        resolved(host, netif_ip4_gw(netif_default), ctx);
    else {
        ip_addr_t addr;
        err_t rc = cm4_resolve(host, &addr, resolved, ctx);
        if (!rc)
            resolved(host, &addr, ctx);
        else if (rc != ERR_INPROGRESS)
            finish("DNS failed");
    }
}
