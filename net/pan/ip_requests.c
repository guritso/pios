#include "lwip/apps/http_client.h"
#include "lwip/dns.h"
#include "lwip/icmp.h"
#include "lwip/inet_chksum.h"
#include "lwip/netif.h"
#include "lwip/raw.h"
#include "pan.h"
#include "pios/net.h"
#include <stdio.h>
#include <string.h>

static struct raw_pcb *icmp;
static char ticket[9];
static uint32_t begun, sequence, tag;
static ip_addr_t target;
static int active;
static void finish(const char *body)
{
    char text[128], reply[MSG];
    snprintf(text, sizeof text, "%s %s", ticket, body);
    active = 0;
    net_complete(text, reply, 0);
}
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
    if (active == 3 && (uintptr_t)ctx == sequence) {
        for (struct pbuf *q = p; q && filled < 96; q = q->next)
            for (unsigned i = 0; i < q->len && filled < 96; i++)
                preview_byte(((uint8_t *)q->payload)[i]);
    }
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
static void http_get(char *url)
{
    static const httpc_connection_t cfg = {.headers_done_fn = headers, .result_fn = http_done};
    if (strncmp(url, "http://", 7)) {
        finish("Use get http://HOST/PATH");
        return;
    }
    char *host = url + 7;
    char *path = strchr(host, '/');
    char uri[64] = "/";
    if (path) {
        strcpy(uri, path);
        *path = 0;
    }
    unsigned port = 80;
    char *sep = strchr(host, ':');
    if (sep) {
        *sep++ = 0;
        port = 0;
        while (*sep) {
            if (*sep < '0' || *sep > '9' || port > 6553) {
                finish("EINVAL");
                return;
            }
            port = port * 10 + *sep++ - '0';
        }
    }
    if (!*host || !port || port > 65535) {
        finish("EINVAL");
        return;
    }
    filled = 0;
    active = 3;
    if (httpc_get_file_dns(host, port, uri, &cfg, http_body, (void *)(uintptr_t)sequence, NULL))
        finish("HTTP start failed");
}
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
    struct pbuf *p = pbuf_alloc(PBUF_IP, 12, PBUF_RAM);
    if (!p) {
        finish("ENOMEM");
        return;
    }
    uint8_t *data = p->payload;
    memset(data, 0, 12);
    data[0] = ICMP_ECHO;
    tag = pan_random();
    memcpy(data + 4, &sequence, 4);
    memcpy(data + 8, &tag, 4);
    uint16_t sum = inet_chksum(data, 12);
    memcpy(data + 2, &sum, 2);
    begun = uptime_ms;
    active = 2;
    err_t rc = raw_sendto(icmp, p, ip);
    pbuf_free(p);
    if (rc)
        finish("ICMP send failed");
}
void ip_requests(int up)
{
    if (!up) {
        active = 0;
        return;
    }
    if (active) {
        if (uptime_ms - begun >= (active == 3 ? 15000u : 5000u))
            finish("timeout");
        return;
    }
    char req[MSG];
    net_next(req);
    if (strlen(req) < 10 || req[8] != ' ')
        return;
    memcpy(ticket, req, 8);
    char *host = req + 14;
    if (!++sequence)
        sequence++;
    begun = uptime_ms;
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
        err_t rc = dns_gethostbyname(host, &addr, resolved, ctx);
        if (!rc)
            resolved(host, &addr, ctx);
        else if (rc != ERR_INPROGRESS)
            finish("DNS failed");
    }
}
