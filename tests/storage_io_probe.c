#include "user.h"
#define C(x) do{if(!(x)){unsigned l=__LINE__;char b[3]={'0'+l/10,'0'+l%10,'\n'};sys_write(1,"FAIL ",5);sys_write(1,b,3);sys_exit(1);}}while(0)
static int truncfd(int fd,int n){return (int)svc3(SYS_FTRUNCATE,fd,n,0);}
static int syncfd(int fd){return (int)svc3(SYS_FSYNC,fd,0,0);}
void _start(void){
    int fd=sys_open("/sd/rms.dat",O_RDWR|O_CREAT|O_TRUNC);
    C(fd>=0); C(sys_write(fd,"abcdef",6)==6); C(syncfd(fd)==0);
    C(sys_lseek(fd,5,SEEK_SET_)==5);
    C(truncfd(fd,3)==0);
    C(sys_lseek(fd,0,SEEK_CUR_)==5);
    char b[8];
    C(sys_read(fd,b,1)==0);
    C(sys_write(fd,"Z",1)==1); C(syncfd(fd)==0);
    C(sys_lseek(fd,0,SEEK_SET_)==0);
    C(sys_read(fd,b,6)==6);
    C(b[0]=='a'&&b[1]=='b'&&b[2]=='c'&&b[3]==0&&b[4]==0&&b[5]=='Z');
    C(truncfd(fd,8)==0);
    C(sys_lseek(fd,0,SEEK_CUR_)==6);
    C(sys_read(fd,b,2)==2&&b[0]==0&&b[1]==0);
    C(truncfd(fd,-1)<0); C(syncfd(-1)<0);
    C(syncfd(fd)==0); C(sys_close(fd)==0);
    fd=sys_open("/sd/rms.dat",O_RDONLY); C(fd>=0);
    C(truncfd(fd,2)<0); C(sys_read(fd,b,8)==8);
    C(b[0]=='a'&&b[1]=='b'&&b[2]=='c'&&b[3]==0&&b[4]==0&&b[5]=='Z'&&b[6]==0&&b[7]==0);
    C(sys_close(fd)==0);
    C(svc3(SYS_RENAME_NOREPLACE,(uintptr_t)"/sd/rms.dat",(uintptr_t)"/sd/rms.new",0)==0);
    fd=sys_open("/sd/keep.dat",O_WRONLY|O_CREAT|O_TRUNC);C(fd>=0);
    C(sys_write(fd,"KEEP",4)==4);C(sys_close(fd)==0);
    C(svc3(SYS_RENAME_NOREPLACE,(uintptr_t)"/sd/rms.new",(uintptr_t)"/sd/keep.dat",0)<0);
    C(svc3(SYS_RENAME_NOREPLACE,(uintptr_t)"/sd/rms.new",(uintptr_t)"/sd/rms.dat",0)==0);
    C(sys_mkdir("/sd/dir")==0);
    C(svc3(SYS_RENAME_NOREPLACE,(uintptr_t)"/sd/rms.dat",(uintptr_t)"/sd/dir",0)<0);
    sys_write(1,"RMS IO PASS\n",12);sys_exit(0);
}
