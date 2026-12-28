/* Native TLS transport: raw lwIP, pinned wolfSSL, local trust and RTC.
 * No user data is sent until the full peer chain and hostname are verified. */
#include "pios/memory.h"
#include "https.h"
#include "pios.h"
#include "pios/proc.h"
#include "pios/storage.h"
#include "pios/sysconfig.h"
#include "drivers/rtc/rtc.h"
#include "lwip/dns.h"
#include "lwip/tcp.h"
#include "wolfssl/ssl.h"
#include "wolfssl/error-ssl.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern err_t cm4_resolve(const char *, ip_addr_t *, dns_found_callback, void *);
enum { IDLE, PREPARE, DNS, TCP, HANDSHAKE, READY, FAILED };
enum { WORK_PREPARE, WORK_CONNECT };
static struct {
    unsigned state, seq, started;
    int cancel, retained, work, result, want, initialised, eof, failed;
    uint16_t port;
    char host[128], error[80];
    struct tcp_pcb *pcb;
    struct pbuf *rx;
    WOLFSSL_CTX *ctx;
    WOLFSSL *ssl;
} tls;
static unsigned next_seq;
static time_t utc_start;
static unsigned utc_ms;

/* The freestanding SDK lacks this libc routine used by wolfSSL's PEM parser. */
char *strstr(const char *s,const char *needle)
{
    if(!*needle)return (char *)s;
    size_t n=strlen(needle);
    for(;*s;s++)if(*s==*needle&&!strncmp(s,needle,n))return (char *)s;
    return NULL;
}

static unsigned leap(unsigned y) { return !(y % 4) && (y % 100 || !(y % 400)); }
static unsigned monthlen(unsigned y, unsigned m)
{
    static const uint8_t lens[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    return lens[m-1] + (m == 2 && leap(y));
}

/* RTC is local civil time, never silently treated as UTC. */
static int clock_prepare(void)
{
    FIL f; UINT n = 0; char text[18];
    const struct sysconfig *paths=sysconfig_read();
    if (!paths || f_open(&f,paths->zone,FA_READ)) return -1;
    FRESULT fr = f_read(&f,text,sizeof text-1,&n);
    int eof = f_eof(&f); f_close(&f);
    if (fr || !n || !eof) return -1;
    text[n] = 0;
    char *p = text; int sign = 1, offset = 0;
    if (*p == '-' || *p == '+') { if (*p++ == '-') sign = -1; }
    if (*p < '0' || *p > '9') return -1;
    while (*p >= '0' && *p <= '9') {
        offset = offset * 10 + (*p++ - '0');
        if (offset > 840) return -1;
    }
    while (*p == '\r' || *p == '\n' || *p == ' ' || *p == '\t') p++;
    if (*p) return -1;
    struct pios_calendar c;
    if (rtc_read_calendar(&c) || c.year < 1980 || c.year > 2099 ||
        c.month < 1 || c.month > 12 || c.day < 1 || c.day > monthlen(c.year,c.month) ||
        c.hour > 23 || c.minute > 59 || c.second > 59) return -1;
    unsigned days = 0;
    for (unsigned y=1970; y<c.year; y++) days += 365 + leap(y);
    for (unsigned m=1; m<c.month; m++) days += monthlen(c.year,m);
    int64_t epoch = ((int64_t)(days+c.day-1)*24+c.hour)*3600+c.minute*60+c.second;
    epoch -= sign * offset * 60;
    utc_start = (time_t)epoch;
    if ((int64_t)utc_start != epoch || utc_start <= 0) { utc_start=0; return -1; }
    utc_ms=uptime_ms;
    return 0;
}

time_t pios_tls_time(time_t *out)
{
    time_t t = utc_start ? utc_start + (uptime_ms - utc_ms)/1000 : (time_t)-1;
    if (out) *out=t;
    return t;
}

struct tm *pios_tls_gmtime(const time_t *time, struct tm *out)
{
    if (!time || !out || *time < 0 || (uint64_t)*time > UINT64_C(4133980799)) return NULL;
    uint64_t t = (uint64_t)*time;
    unsigned days = (unsigned)(t/86400), y=1970, m=1, d=days;
    while (d >= 365 + leap(y)) { d-=365+leap(y); y++; }
    memset(out,0,sizeof *out);
    out->tm_yday=d; out->tm_wday=(days+4)%7;
    while(d>=monthlen(y,m)) {d-=monthlen(y,m);m++;}
    out->tm_year=y-1900; out->tm_mon=m-1; out->tm_mday=d+1;
    out->tm_hour=t/3600%24; out->tm_min=t/60%60; out->tm_sec=t%60;
    return out;
}

static void error_text(const char *stage, int error)
{
    if (error) snprintf(tls.error,sizeof tls.error,"HTTPS %s (%d)",stage,error);
    else snprintf(tls.error,sizeof tls.error,"HTTPS %s",stage);
}

/* Parse PEM one certificate at a time; the whole bundle never occupies RAM.
 * Unsupported or malformed anchors fail the configured file rather than
 * silently replacing the user's trust policy. No untrusted self-signatures. */
static int load_ca(void)
{
    static const char begin[]="-----BEGIN CERTIFICATE-----";
    static const char end[]="-----END CERTIFICATE-----";
    unsigned started=uptime_ms;
    FIL f;
    if (f_open(&f,"1:/etc/tls/ca.pem",FA_READ)) { error_text("missing /etc/tls/ca.pem",0); return -1; }
    char *pem=NULL, line[32]; unsigned used=0, cap=0, col=0, roots=0;
    uint8_t chunk[256]; int inside=0, rc=0; UINT got;
    do {
        if(tls.cancel){rc=-1;break;}
        if (f_read(&f,chunk,sizeof chunk,&got)) { rc=-1; break; }
        for (unsigned i=0; i<got && !rc; i++) {
            char c=(char)chunk[i];
            if (inside) {
                if (used+1>=cap) {
                    unsigned next=cap ? cap*2 : 1024;
                    if (next <= cap) { rc=-1; break; }
                    char *p=krealloc(MEM_TLS, pem,next);
                    if (!p) {rc=-1;break;}
                    pem=p; cap=next;
                }
                pem[used++]=c;
            }
            if (c!='\n') { if(c!='\r' && col<sizeof line-1) line[col++]=c; continue; }
            line[col]=0; col=0;
            if (!inside && !strcmp(line,begin)) {
                inside=1; used=0;
                if (cap<sizeof begin) { char *p=krealloc(MEM_TLS, pem,1024); if(!p){rc=-1;break;} pem=p;cap=1024; }
                memcpy(pem,begin,sizeof begin-1); used=sizeof begin-1; pem[used++]='\n';
            } else if (inside && !strcmp(line,end)) {
                pem[used]=0;
                int r=wolfSSL_CTX_load_verify_buffer(tls.ctx,(unsigned char *)pem,used,WOLFSSL_FILETYPE_PEM);
                if(r!=WOLFSSL_SUCCESS){error_text("CA certificate rejected",r);rc=-1;break;}
                roots++; inside=0; used=0;
            }
        }
    } while(got && !rc);
    if(!rc && inside && col && col<sizeof line) {
        line[col]=0;
        if(!strcmp(line,end)) {
            pem[used]=0;
            int r=wolfSSL_CTX_load_verify_buffer(tls.ctx,(unsigned char *)pem,used,WOLFSSL_FILETYPE_PEM);
            if(r==WOLFSSL_SUCCESS) {roots++;inside=0;}
            else {error_text("CA certificate rejected",r);rc=-1;}
        }
    }
    free(pem); f_close(&f);
    if(rc || inside || !roots) { if(!tls.error[0]) error_text("CA read/format/ENOMEM",0);return -1; }
    char detail[48];snprintf(detail,sizeof detail,"%u trust anchors %u ms",roots,uptime_ms-started);
    klog("https","CA",detail);
    return 0;
}

/* pbuf ownership is retained until wolfSSL consumes bytes. TCP window
 * acknowledgements reflect actual consumption instead of copied buffers. */
static int receive(WOLFSSL *ssl,char *out,int len,void *arg)
{
    (void)ssl;(void)arg;
    if(tls.cancel || tls.failed) return WOLFSSL_CBIO_ERR_GENERAL;
    if(!tls.rx) return tls.eof ? WOLFSSL_CBIO_ERR_CONN_CLOSE : WOLFSSL_CBIO_ERR_WANT_READ;
    unsigned n=(unsigned)len;
    if(n>tls.rx->tot_len)n=tls.rx->tot_len;
    if(pbuf_copy_partial(tls.rx,out,n,0)!=n)return WOLFSSL_CBIO_ERR_GENERAL;
    tls.rx=pbuf_free_header(tls.rx,n);
    if(tls.pcb)tcp_recved(tls.pcb,n);
    return (int)n;
}

static int transmit(WOLFSSL *ssl,char *in,int len,void *arg)
{
    (void)ssl;(void)arg;
    if(tls.cancel || tls.failed || !tls.pcb)return WOLFSSL_CBIO_ERR_GENERAL;
    unsigned n=(unsigned)len;
    if(n>tcp_sndbuf(tls.pcb))n=tcp_sndbuf(tls.pcb);
    if(!n)return WOLFSSL_CBIO_ERR_WANT_WRITE;
    err_t r=tcp_write(tls.pcb,in,n,TCP_WRITE_FLAG_COPY);
    if(r==ERR_MEM)return WOLFSSL_CBIO_ERR_WANT_WRITE;
    if(r)return WOLFSSL_CBIO_ERR_GENERAL;
    tcp_output(tls.pcb);
    return (int)n;
}

static void close_resources(void)
{
    if(tls.pcb) {
        int graceful=tls.state==READY&&!tls.failed&&!tls.cancel;
        if(graceful&&tls.ssl)(void)wolfSSL_shutdown(tls.ssl);
        struct tcp_pcb *p=tls.pcb; tls.pcb=NULL;
        tcp_arg(p,NULL);tcp_recv(p,NULL);tcp_err(p,NULL);tcp_sent(p,NULL);tcp_poll(p,NULL,0);
        if(!graceful||tcp_close(p)!=ERR_OK)tcp_abort(p);
    }
    if(tls.rx){pbuf_free(tls.rx);tls.rx=NULL;}
    if(tls.ssl){wolfSSL_free(tls.ssl);tls.ssl=NULL;}
    if(tls.ctx){wolfSSL_CTX_free(tls.ctx);tls.ctx=NULL;}
    if(tls.initialised){wolfSSL_Cleanup();tls.initialised=0;}
    utc_start=0;
}

static void fail(const char *stage,int rc)
{
    if(!tls.error[0])error_text(stage,rc);
    close_resources();tls.state=FAILED;
}

static err_t tcp_recv_cb(void *arg,struct tcp_pcb *pcb,struct pbuf *p,err_t err)
{
    if((uintptr_t)arg!=tls.seq || pcb!=tls.pcb || tls.cancel || err!=ERR_OK) {
        if(p)pbuf_free(p);
        tls.failed=1;
        return ERR_OK;
    }
    if(!p){tls.eof=1;return ERR_OK;}
    if(tls.rx) {
        if(p->tot_len>65535u-tls.rx->tot_len)return ERR_MEM;
        pbuf_cat(tls.rx,p);
    } else tls.rx=p;
    return ERR_OK;
}

static void tcp_err_cb(void *arg,err_t err)
{
    if((uintptr_t)arg==tls.seq){tls.pcb=NULL;tls.failed=1;error_text("TCP error",err);}
}

static err_t tcp_connected_cb(void *arg,struct tcp_pcb *pcb,err_t err)
{
    if((uintptr_t)arg!=tls.seq || pcb!=tls.pcb || tls.cancel || err!=ERR_OK) {tls.failed=1;return ERR_OK;}
    tls.state=HANDSHAKE;tcp_recv(pcb,tcp_recv_cb);return ERR_OK;
}

static void dns_done(const char *name,const ip_addr_t *addr,void *arg)
{
    (void)name;
    if(tls.state!=DNS || (uintptr_t)arg!=tls.seq || tls.cancel)return;
    if(!addr || ip_addr_isany(addr)){tls.failed=1;error_text("DNS failed",0);return;}
    tls.pcb=tcp_new();
    if(!tls.pcb){tls.failed=1;error_text("ENOMEM",0);return;}
    tls.state=TCP;
    tcp_arg(tls.pcb,arg);tcp_err(tls.pcb,tcp_err_cb);
    err_t rc=tcp_connect(tls.pcb,addr,tls.port,tcp_connected_cb);
    if(rc){tls.failed=1;error_text("connect failed",rc);}
}

static int prepare(void)
{
    if(clock_prepare()){error_text("check RTC and TLS UTC offset",0);return -1;}
    if(wolfSSL_Init()!=WOLFSSL_SUCCESS){error_text("TLS init failed",0);return -1;}
    tls.initialised=1;
    tls.ctx=wolfSSL_CTX_new(wolfTLSv1_2_client_method());
    if(!tls.ctx){error_text("TLS context/ENOMEM",0);return -1;}
    wolfSSL_CTX_set_verify(tls.ctx,WOLFSSL_VERIFY_PEER,NULL);
    if(wolfSSL_CTX_set_cipher_list(tls.ctx,"ECDHE-ECDSA-AES128-GCM-SHA256:ECDHE-RSA-AES128-GCM-SHA256")!=WOLFSSL_SUCCESS){error_text("cipher configuration",0);return -1;}
    if(load_ca())return -1;
    wolfSSL_CTX_SetIORecv(tls.ctx,receive);wolfSSL_CTX_SetIOSend(tls.ctx,transmit);
    tls.ssl=wolfSSL_new(tls.ctx);
    if(!tls.ssl){error_text("TLS session/ENOMEM",0);return -1;}
    ip_addr_t ip;
    int rc;
    if(ipaddr_aton(tls.host,&ip))rc=wolfSSL_check_ip_address(tls.ssl,tls.host);
    else {
        rc=wolfSSL_check_domain_name(tls.ssl,tls.host);
        if(rc==WOLFSSL_SUCCESS)rc=wolfSSL_UseSNI(tls.ssl,WOLFSSL_SNI_HOST_NAME,tls.host,strlen(tls.host));
    }
    if(rc!=WOLFSSL_SUCCESS){error_text("hostname setup",rc);return -1;}
    wolfSSL_set_using_nonblock(tls.ssl,1);
    return 0;
}

static void work(void *arg)
{
    (void)arg;
    if(tls.work==WORK_PREPARE)tls.result=prepare();
    else {
        int rc=wolfSSL_connect(tls.ssl);
        tls.result=rc==WOLFSSL_SUCCESS ? 0 : wolfSSL_get_error(tls.ssl,rc);
    }
}

int https_worker_busy(void){return tls.retained;}

int tls_stream_start(const char *host,uint16_t port)
{
    if(tls.state!=IDLE)return -EBUSY_;
    if(!host || !*host || strlen(host)>=sizeof tls.host || !port)return -EINVAL_;
    for(const char *p=host;*p;p++)if(!((*p>='a'&&*p<='z')||(*p>='A'&&*p<='Z')||(*p>='0'&&*p<='9')||*p=='-'||*p=='.'))return -EINVAL_;
    memset(&tls,0,sizeof tls);tls.state=PREPARE;tls.started=uptime_ms;
    if(!++next_seq)++next_seq;
    tls.seq=next_seq;tls.port=port;strcpy(tls.host,host);return 0;
}

void tls_stream_poll(int up)
{
    if(tls.state==IDLE||tls.state==FAILED)return;
    if(!up)tls.cancel=1;
    if(tls.state!=READY && uptime_ms-tls.started>=60000) {tls.failed=1;error_text("handshake timeout",0);}
    if(tls.retained){if(!proc_ssh_step(NULL,NULL))return;tls.retained=0;}
    else {
        if(tls.cancel||tls.failed)goto done;
        if(tls.state!=PREPARE&&tls.state!=HANDSHAKE)return;
        if(ssh_handshake_busy())return;
        if(tls.state==HANDSHAKE && ((tls.want==WOLFSSL_ERROR_WANT_READ&&!tls.rx&&!tls.eof)||
           (tls.want==WOLFSSL_ERROR_WANT_WRITE&&tls.pcb&&!tcp_sndbuf(tls.pcb))))return;
        tls.work=tls.state==PREPARE?WORK_PREPARE:WORK_CONNECT;
        if(!proc_ssh_step(work,NULL)){tls.retained=1;return;}
    }
    if(tls.cancel||tls.failed)goto done;
    if(tls.work==WORK_PREPARE){
        if(tls.result){fail("TLS prepare",tls.result);return;}
        tls.state=DNS;
        ip_addr_t addr;void *ctx=(void *)(uintptr_t)tls.seq;
        err_t rc=cm4_resolve(tls.host,&addr,dns_done,ctx);
        if(rc==ERR_OK)dns_done(tls.host,&addr,ctx);
        else if(rc!=ERR_INPROGRESS)fail("DNS failed",rc);
    } else if(!tls.result){
        char detail[32];
        snprintf(detail,sizeof detail,"%u ms",uptime_ms-tls.started);
        klog("https","ready",detail);
        tls.state=READY;
    }
    else if(tls.result==WOLFSSL_ERROR_WANT_READ||tls.result==WOLFSSL_ERROR_WANT_WRITE)tls.want=tls.result;
    else fail("verification/handshake failed",tls.result);
    return;
done:
    if(tls.cancel){close_resources();tls.state=IDLE;}
    else fail("transport failed",0);
}

int tls_stream_status(void)
{
    return tls.state==READY?1:tls.state==FAILED||tls.state==IDLE?-EIO_:0;
}

static int transfer_error(int rc,int reading)
{
    int e=wolfSSL_get_error(tls.ssl,rc);
    if(e==WOLFSSL_ERROR_WANT_READ||e==WOLFSSL_ERROR_WANT_WRITE)return -EAGAIN_;
    if(reading && e==WOLFSSL_ERROR_ZERO_RETURN &&
       (wolfSSL_get_shutdown(tls.ssl)&WOLFSSL_RECEIVED_SHUTDOWN))return 0;
    error_text("TLS record failed",e);tls.failed=1;return -EIO_;
}

int tls_stream_read(void *out,unsigned len)
{
    if(tls.state!=READY || tls.failed)return -EIO_;
    if(!len || len>0x7fffffffu)return -EINVAL_;
    int rc=wolfSSL_read(tls.ssl,out,(int)len);
    return rc>0?rc:transfer_error(rc,1);
}

int tls_stream_write(const void *data,unsigned len)
{
    if(tls.state!=READY || tls.failed)return -EIO_;
    if(!len || len>0x7fffffffu)return -EINVAL_;
    int rc=wolfSSL_write(tls.ssl,data,(int)len);
    return rc>0?rc:transfer_error(rc,0);
}

const char *tls_stream_error(void){return tls.error[0]?tls.error:"HTTPS transport failed";}

void tls_stream_close(void)
{
    if(tls.retained){tls.cancel=1;return;}
    close_resources();tls.state=IDLE;
}
