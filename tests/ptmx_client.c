/* Runs on PiOS/ARM, not on the host. Exercises real user syscalls and sh. */
#include "user.h"
#include "env.h"

#define CHECK(ok) do { if (!(ok)) { put("FAIL "); put_uint(__LINE__); put("\n"); sys_exit(1); } } while (0)
static unsigned char octet(unsigned index) { return 32u + (index & 63u); }

static void send_bytes(int fd, const char *v, unsigned n)
{
    for (unsigned i = 0; i < n; ) {
        int sent = sys_write(fd, v+i, n-i);
        if (sent == -EAGAIN_) { svc3(SYS_SLEEP_MS, 1,0,0); continue; }
        CHECK(sent > 0); i += (unsigned)sent;
    }
}

static void until(int fd, const char *end)
{
    unsigned matched = 0;
    while (end[matched]) {
        char c;
        int n = sys_read(fd, &c, 1);
        if (n == -EAGAIN_) { CHECK(sys_ioctl(fd,PTM_WAIT,(void *)1000) >= 0); continue; }
        CHECK(n == 1);
        sys_write(1,&c,1);
        matched = c == end[matched] ? matched + 1 : c == end[0];
    }
}

__attribute__((noreturn)) void _start(int argc, char **argv, char **envp)
{
    (void)envp;
    if (argc == 2 && str_eq(argv[1],"writer")) {
        CHECK(sys_ioctl(0,TIOCGPTY,0) == 1);
        char scratch;
        CHECK(sys_read(3,&scratch,1) == -EBADF_); /* no inherited master */
        struct winsize w;
        CHECK(sys_ioctl(0,TIOCGWINSZ,&w) == 0 && w.ws_row==12 && w.ws_col==31);
        char block[240];
        for (unsigned off=0;off<4096;) {
            unsigned n=4096-off < sizeof block ? 4096-off : sizeof block;
            for (unsigned i=0; i<n; i++) block[i]=(char)octet(off+i);
            CHECK(sys_write(1,block,n)==(int)n); off+=n;
        }
        sys_exit(7);
    }
    if (argc == 2 && str_eq(argv[1],"altwriter")) {
        CHECK(sys_ioctl(1,TIOCENTERALT,0)==1);
        CHECK(svc3(SYS_IOCTL,1,TIOCALTWAIT,1000)==('+'+1));
        char block[240];
        for (unsigned i=0;i<sizeof block;i++) block[i]='X';
        for (unsigned i=0;i<10;i++) CHECK(sys_write(1,block,sizeof block)==sizeof block);
        /* The original frame deadline elapsed while waiting for PTY space. */
        CHECK(svc3(SYS_IOCTL,1,TIOCALTWAIT,5000)==0);
        sys_exit(0);
    }
    if (argc == 2 && str_eq(argv[1],"sleep")) {
        for (;;) svc3(SYS_SLEEP_MS, 10000,0,0);
    }
    if (argc == 2 && str_eq(argv[1],"group")) {
        CHECK(svc3(SYS_GETPGRP,0,0,0)==svc3(SYS_GETPID,0,0,0));
        sys_exit(23);
    }
    char c;
    CHECK(sys_open("/dev/ptmx",O_RDONLY) == -EINVAL_);
    int master = sys_open("/dev/ptmx",O_RDWR);
    CHECK(master >= 3 && sys_read(master,&c,1)==-EAGAIN_);
    CHECK(svc3(SYS_DUP,master,(unsigned)-1,0)==-EINVAL_);
    CHECK(sys_ioctl(master,PTM_START,(void *)1)==-EFAULT_);
    struct winsize w={10,26,160,128};
    CHECK(sys_ioctl(master,PTM_WINSIZE,&w)==0);
    int sh=sys_ioctl(master,PTM_START,0);
    CHECK(sh>0 && sys_ioctl(master,PTM_START,0)==-EBUSY_);
    put("PRIVATE-PTY:"); put_uint((unsigned)sh); put("\n");
    until(master," $ ");
    send_bytes(master,"stty size\r",10);
    until(master,"10 26\r\n"); until(master," $ ");
    send_bytes(master,"echo term | wc -c\r",18);
    until(master,"5\r\n"); until(master," $ ");
    send_bytes(master,"top\r",4); until(master,"\033[?1049h"); until(master,"PPID");
    send_bytes(master,"q",1); until(master,"\033[?1049l"); until(master," $ ");
    send_bytes(master,"top\r",4); until(master,"\033[?1049h"); until(master,"PPID");
    send_bytes(master,"\3",1); until(master,"\033[?1049l");
    until(master,"\033[31m$\033[0m "); /* interrupted job status turns the prompt red */
    send_bytes(master,"exit\r",5);
    int status;
    CHECK(sys_wait(sh,&status)==sh);
    int n; while ((n=sys_read(master,&c,1))>0) {}
    CHECK(n==0 && sys_write(master,"x",1)==-EPIPE_);
    CHECK((sys_ioctl(master,PTM_WAIT,0)&PTM_HUP)!=0);
    CHECK(sys_close(master)==0);

    master=sys_open("/dev/ptmx",O_RDWR);
    w.ws_row=12; w.ws_col=31; CHECK(sys_ioctl(master,PTM_WINSIZE,&w)==0);
    char *const childv[]={"ptyprobe","writer",0};
    struct ptm_exec req={"/sd/ptyprobe.elf",2,childv,0};
    int pid=sys_ioctl(master,PTM_START,&req); CHECK(pid>0);
    svc3(SYS_SLEEP_MS,200,0,0); /* fill the ring and block the producer */
    char chunk[87]; unsigned pos=0;
    while ((n = sys_read(master,chunk,sizeof chunk)) != 0) {
        if (n==-EAGAIN_) { (void)sys_ioctl(master,PTM_WAIT,(void *)300); continue; }
        CHECK(n>0);
        for (int j=0;j<n;j++,pos++) CHECK((unsigned char)chunk[j]==octet(pos));
    }
    CHECK(pos==4096 && sys_wait(pid,&status)==pid && status==7);
    CHECK(sys_close(master)==0);
    /* A key completes the timed wait. Its expired deadline must never
     * reschedule a writer before the master actually drains the queue. */
    char *const altv[]={"ptyprobe","altwriter",0};
    req.argv=altv;
    master=sys_open("/dev/ptmx",O_RDWR); CHECK(master>=3);
    pid=sys_ioctl(master,PTM_START,&req); CHECK(pid>0);
    do {
        n=sys_read(master,chunk,sizeof chunk);
        if (n==-EAGAIN_) svc3(SYS_SLEEP_MS,5,0,0);
    } while (n==-EAGAIN_);
    CHECK(n==8);
    send_bytes(master,"+",1);
    svc3(SYS_SLEEP_MS,1200,0,0);
    pos=0;
    while ((n=sys_read(master,chunk,sizeof chunk))!=0) {
        if (n==-EAGAIN_) { (void)sys_ioctl(master,PTM_WAIT,(void *)300); continue; }
        CHECK(n>0);
        for (int j=0;j<n;j++) if (chunk[j]=='X') pos++;
    }
    CHECK(pos==2400 && sys_wait(pid,&status)==pid && status==0);
    CHECK(sys_close(master)==0);
    /* Observe a newer child exit while the first child's session is alive. */
    CHECK(sys_waitpid(-1,&status,WAIT_NOHANG)==-ECHILD_);
    /* Leaving the owner without close must release the second worker too. */
    char *const sleepv[]={"ptyprobe","sleep",0};
    req.argv=sleepv; master=sys_open("/dev/ptmx",O_RDWR); CHECK(master>=3);
    int sleeping=sys_ioctl(master,PTM_START,&req);
    CHECK(sleeping>0 && sys_waitpid(-1,&status,WAIT_NOHANG)==0);
    char *const groupv[]={"ptyprobe","group",0};
    CHECK(spawnve_flags(req.path,2,groupv,0,0x80000000u)==-EINVAL_);
    int group=spawnve_flags(req.path,2,groupv,0,SPAWN_NEW_PGROUP); CHECK(group>0);
    int done;
    while (!(done=sys_waitpid(-1,&status,WAIT_NOHANG))) svc3(SYS_SLEEP_MS,1,0,0);
    CHECK(done==group && status==23);
    CHECK(sys_waitpid(sleeping,&status,WAIT_NOHANG)==0);
    CHECK(sys_waitpid(-1,&status,2)==-EINVAL_);
    CHECK(sys_waitpid(0,&status,WAIT_NOHANG)==-EINVAL_);
    put("PTMX-PASS\n"); sys_exit(0);
}
