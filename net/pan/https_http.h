#pragma once
#include <stdint.h>
#include <string.h>

/* Incremental HTTP/1.x framing, independent of the underlying TLS stream.
 * The preview is bounded intentionally; the response is consumed in full.
 * Reject ambiguous lengths, invalid chunk framing and truncation. */
enum hh_state { HH_HEADERS, HH_BODY, HH_CHUNKSIZE, HH_CHUNKDATA, HH_CHUNKCR,
    HH_CHUNKLF, HH_TRAILERS, HH_DONE, HH_ERROR };
struct https_http {
    enum hh_state state;
    unsigned n, cr, status, seen_length, chunked, filled;
    uint32_t length, received, remaining;
    char line[2048], preview[97];
};
static int hh_ci_equal(const char *a,const char *b)
{
    while(*a&&*b){unsigned c=(unsigned char)*a++,d=(unsigned char)*b++;
        if(c>='A'&&c<='Z')c+=32;if(d>='A'&&d<='Z')d+=32;
        if(c!=d)return 0;
    }
    return !*a&&!*b;
}
static int hh_decimal(const char *s,uint32_t *value)
{
    uint32_t n=0;if(!*s)return 0;
    while(*s){unsigned d=(unsigned char)*s++-'0';if(d>9||n>(UINT32_MAX-d)/10)return 0;n=n*10+d;}
    *value=n;return 1;
}
static int hh_line(struct https_http *p)
{
    char *s=p->line;
    if(p->state==HH_CHUNKSIZE){
        uint32_t n=0;unsigned digits=0;
        while(*s&&*s!=';'){
            unsigned c=(unsigned char)*s++,d;
            if(c>='0'&&c<='9')d=c-'0';else if(c>='a'&&c<='f')d=c-'a'+10;else if(c>='A'&&c<='F')d=c-'A'+10;else return 0;
            if(++digits>8)return 0;n=n*16+d;
        }
        if(!digits)return 0;p->remaining=n;p->state=n?HH_CHUNKDATA:HH_TRAILERS;return 1;
    }
    if(p->state==HH_TRAILERS){if(!*s)p->state=HH_DONE;else if(!strchr(s,':'))return 0;return 1;}
    if(!p->status){
        if(strncmp(s,"HTTP/1.",7)||(s[7]!='0'&&s[7]!='1')||s[8]!=' '||strlen(s)<12||
            s[9]<'1'||s[9]>'5'||s[10]<'0'||s[10]>'9'||s[11]<'0'||s[11]>'9'||(s[12]&&s[12]!=' '))return 0;
        p->status=(s[9]-'0')*100+(s[10]-'0')*10+s[11]-'0';
        return p->status!=101;
    }
    if(!*s){
        if(p->status<200){p->status=p->seen_length=p->chunked=0;p->length=0;return 1;}
        if(p->seen_length&&p->chunked)return 0;
        if(p->status==204||p->status==304||(p->seen_length&&!p->length))p->state=HH_DONE;
        else p->state=p->chunked?HH_CHUNKSIZE:HH_BODY;
        return 1;
    }
    char *v=strchr(s,':');if(!v||v==s||*s==' '||*s=='\t')return 0;*v++=0;
    while(*v==' '||*v=='\t')v++;
    unsigned n=strlen(v);while(n&&(v[n-1]==' '||v[n-1]=='\t'))v[--n]=0;
    if(hh_ci_equal(s,"Content-Length")){
        if(p->seen_length||!hh_decimal(v,&p->length))return 0;p->seen_length=1;
    }else if(hh_ci_equal(s,"Transfer-Encoding")){
        if(p->chunked||!hh_ci_equal(v,"chunked"))return 0;p->chunked=1;
    }else if(hh_ci_equal(s,"Content-Encoding")&&!hh_ci_equal(v,"identity"))return 0;
    return 1;
}
static int hh_feed(struct https_http *p,const void *data,unsigned n)
{
    const uint8_t *b=data;
    while(n--&&p->state!=HH_DONE&&p->state!=HH_ERROR){
        unsigned c=*b++;
        if(p->state==HH_HEADERS||p->state==HH_CHUNKSIZE||p->state==HH_TRAILERS){
            if(p->cr){if(c!='\n'){p->state=HH_ERROR;break;}p->line[p->n]=0;
                if(!hh_line(p))p->state=HH_ERROR;p->cr=p->n=0;
            }else if(c=='\r')p->cr=1;
            else if(c==0||c=='\n'||p->n>=sizeof p->line-1)p->state=HH_ERROR;
            else p->line[p->n++]=(char)c;
        }else if(p->state==HH_BODY||p->state==HH_CHUNKDATA){
            if(p->received==UINT32_MAX){p->state=HH_ERROR;break;}
            p->received++;
            if(p->filled<96){p->preview[p->filled++]=c>=32&&c<=126?(char)c:' ';p->preview[p->filled]=0;}
            if(p->state==HH_CHUNKDATA){if(!--p->remaining)p->state=HH_CHUNKCR;}
            else if(p->seen_length&&p->received==p->length)p->state=HH_DONE;
        }else if(p->state==HH_CHUNKCR)p->state=c=='\r'?HH_CHUNKLF:HH_ERROR;
        else if(p->state==HH_CHUNKLF)p->state=c=='\n'?HH_CHUNKSIZE:HH_ERROR;
    }
    return p->state==HH_DONE?1:p->state==HH_ERROR?-1:0;
}
static int hh_eof(struct https_http *p)
{
    return p->state==HH_DONE||(p->state==HH_BODY&&!p->seen_length&&!p->chunked);
}
