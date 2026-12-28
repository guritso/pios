/* Real ARM userspace. Report byte counts to a preallocated fixture file. */
#include "user.h"
#define CHECK(x) do { if (!(x)) { put("FAIL "); put_uint(__LINE__); put("\n"); sys_exit(1); } } while (0)
static char data[4096];
static unsigned fill(int fd)
{
    unsigned n=0;
    for (;;) {
        int rc=sys_write(fd,data,sizeof data);
        if (rc==-ENOSPC_) return n;
        CHECK(rc>0 && n<4*1024*1024);
        n+=(unsigned)rc;
    }
}
static void write_n(int fd,unsigned n)
{
    while (n) { int rc=sys_write(fd,data,n<sizeof data?n:sizeof data); CHECK(rc>0); n-=rc; }
}
void _start(void)
{
    uint32_t numbers[3];
    int a=sys_open("/tmp/first",O_RDWR|O_CREAT|O_TRUNC);
    CHECK(a>=0);
    numbers[0]=fill(a);
    CHECK(numbers[0]>=4096);
    int b=sys_open("/tmp/second",O_RDWR|O_CREAT|O_TRUNC);
    CHECK(b>=0 && sys_write(b,data,1)==-ENOSPC_);
    int keep=sys_open("/sd/KEEP.BIN",O_RDWR|O_CREAT|O_TRUNC);
    CHECK(keep>=0); write_n(keep,4096); CHECK(sys_close(keep)==0);
    CHECK(svc3(SYS_FTRUNCATE,a,0,0)==0);
    CHECK(sys_close(a)==0);
    numbers[1]=fill(b);
    CHECK(numbers[1]>=4096 && sys_close(b)==0);
    CHECK(sys_unlink("/tmp/second")==0);
    a=sys_open("/tmp/first",O_RDWR|O_TRUNC);
    CHECK(a>=0); write_n(a,4096); CHECK(sys_close(a)==0);
    CHECK(svc3(SYS_RENAME_NOREPLACE,(uintptr_t)"/tmp/first",(uintptr_t)"/sd/EXPORT.BIN",0)==0);
    a=sys_open("/tmp/third",O_RDWR|O_CREAT|O_TRUNC);
    CHECK(a>=0); numbers[2]=fill(a); CHECK(sys_close(a)==0);
    CHECK(sys_unlink("/tmp/third")==0);
    a=sys_open("/sd/PROOF.BIN",O_WRONLY);
    CHECK(a>=0 && sys_write(a,numbers,sizeof numbers)==(int)sizeof numbers && sys_close(a)==0);
    put("QUOTA PASS\n"); sys_exit(0);
}
