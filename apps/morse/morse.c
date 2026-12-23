#include "pios/bin.h"
PIOS_PACKAGE_VERSION("1.0.0");
#include "user.h"
#include "pios/light.h"
static const char *const code[36]={" .-"," -..."," -.-."," -.."," ."," ..-."," --."," ...."," .."," .---"," -.-"," .-.."," --"," -."," ---"," .--."," --.-"," .-."," ..."," -"," ..-"," ...-"," .--"," -..-"," -.--"," --.."," -----"," .----"," ..---"," ...--"," ....-"," ....."," -...."," --..."," ---.."," ----."};
static const char *symbol(char c){if(c>='a'&&c<='z') c-=32;if(c>='A'&&c<='Z') return code[c-'A']+1;if(c>='0'&&c<='9')return code[26+c-'0']+1;return 0;}
static int light(unsigned n){return (int)svc3(SYS_LIGHT,LIGHT_KEYPAD_WRITE,n,0);}
static int wait(unsigned n){return (int)svc3(SYS_SLEEP_MS,n*200,0,0);}
__attribute__((noreturn)) void _start(int argc,char **argv,char **envp){
(void)envp;unsigned chars=0; if(argc<2){put("usage: morse TEXT\n");sys_exit(2);}
for(int a=1;a<argc;a++)for(const char *p=argv[a];*p;p++){if(*p!=' '&&!symbol(*p)){put("Letters A-Z and numbers 0-9 only.\n");sys_exit(2);}if(++chars>64){put("Message too long.\n");sys_exit(2);}}
int old=(int)svc3(SYS_LIGHT,LIGHT_KEYPAD_READ,0,0); if(old<0||old>KEYLIGHT_STOCK_LEVEL){put("Keylight unavailable or inherited level unsupported.\n");sys_exit(1);}
int rc=light(0), gap=0; if(!rc)rc=wait(2);
for(int a=1;a<argc&&!rc;a++){if(a>1&&gap)gap=7;for(const char *p=argv[a];*p&&!rc;p++){if(*p==' '){if(gap)gap=7;continue;}if(gap)rc=wait(gap);const char *s=symbol(*p);if(!s)continue;for(;*s&&!rc;s++){rc=light(KEYLIGHT_STOCK_LEVEL);if(!rc)rc=wait(*s=='-'?3:1);if(!rc)rc=light(0);if(!rc&&s[1])rc=wait(1);}gap=3;}}
int restore=light((unsigned)old);if(!rc)rc=restore;if(rc){put("Morse: LED/timer error\n");sys_exit(1);}put("Morse message transmitted.\n");sys_exit(0);}
