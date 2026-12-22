/* Resident applet for the public calendar ABI. The example uses local time. */
static int date_num(const char *s, unsigned n)
{
    int x=0;
    for (unsigned i=0; i<n; ++i) {
        if (s[i]<'0' || s[i]>'9') return -1;
        x=x*10+s[i]-'0';
    }
    return x;
}

static int date_parts(const char *d, const char *t, struct pios_calendar *c)
{
    if (d[4]!='-' || d[7]!='-' || t[2]!=':' || t[5]!=':') return 0;
    int y=date_num(d,4), m=date_num(d+5,2), day=date_num(d+8,2);
    int h=date_num(t,2), min=date_num(t+3,2), s=date_num(t+6,2);
    if (y<0 || m<0 || day<0 || h<0 || min<0 || s<0) return 0;
    c->year=y; c->month=m; c->day=day; c->hour=h; c->minute=min; c->second=s; c->reserved=0;
    return 1;
}

static void date_digits(char *p,unsigned v,unsigned n)
{
    while (n) { p[--n]=(char)('0'+v%10); v/=10; }
}

static void date_main(int argc,char **argv)
{
    struct pios_calendar c;
    int rc;
    if (argc!=1) {
        const char *d=0,*t=0;
        if ((argc==3 || argc==4) && str_eq(argv[1],"-s")) {
            d=argv[2];
            if (argc==4 && text_len(d)==10 && text_len(argv[3])==8) t=argv[3];
            else if (argc==3 && text_len(d)==19 && (d[10]=='T' || d[10]==' ')) t=d+11;
        }
        if (!t || !date_parts(d,t,&c)) { fail(-EINVAL_); return; }
        int id=svc3(SYS_CLOCK,PIOS_CLOCK_SET,(uintptr_t)&c,sizeof c);
        if (id<0) { fail(id); return; }
        while ((rc=svc3(SYS_CLOCK,PIOS_CLOCK_POLL,id,0))==-EAGAIN_) {
            rc=svc3(SYS_SLEEP_MS,16,0,0);
            if (rc<0) break;
        }
        if (rc<0) { fail(rc); return; }
    }
    rc=svc3(SYS_CLOCK,PIOS_CLOCK_READ,(uintptr_t)&c,sizeof c);
    if (rc<0) { fail(rc); return; }
    char buf[]="0000-00-00 00:00:00";
    date_digits(buf,c.year,4); date_digits(buf+5,c.month,2); date_digits(buf+8,c.day,2);
    date_digits(buf+11,c.hour,2); date_digits(buf+14,c.minute,2); date_digits(buf+17,c.second,2);
    put(buf);
}
