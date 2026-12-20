/* Slalom: fixed-point, perspective canyon racing on the PiOS framebuffer. */
#ifndef SLALOM_NATIVE_TEST
#include "cli.h"
#include "graphics.h"
#include "pios/bin.h"
#include "pios/input.h"
#include "pios/keys.h"
PIOS_PACKAGE_VERSION("1.0.0");
#else
#include "test_abi.h"
#endif
#include "atlas.h"
#include "render.h"

enum { END=(ROWS-2)*16, COUNT=62 };
struct race {
    int pos, lane16, vx, speed, boost, flash, next, score, missed, countdown, finished, bank;
    unsigned ticks;
};
static struct race race;
static int pilot, held, impulse;
static unsigned held_key;

static int new_race(int c)
{
    if(!load_course(c)) return 0;
    struct race fresh={0}; race=fresh;
    race.speed=8;race.countdown=COUNT;held=impulse=0;
    return 1;
}

static void clock_text(unsigned ticks,char *s)
{
    unsigned sec=ticks/25u;
    if(sec>=6000)sec=5999;
    s[0]=(char)('0'+sec/600);s[1]=(char)('0'+sec/60%10);s[2]=':';
    s[3]=(char)('0'+sec%60/10);s[4]=(char)('0'+sec%10);s[5]=0;
}
static void twod(int v,char s[3])
{
    unsigned x=(unsigned)clampi(v,0,99);
    s[0]=(char)('0'+x/10);s[1]=(char)('0'+x%10);s[2]=0;
}
static int target_direction(void)
{
    int row=race.pos>>4, last=row+46;
    if(last>=ROWS)last=ROWS-1;
    /* Search only once until this gate has been crossed. Same controls as manual. */
    if(race.next<=row){
        race.next=row+1;
        while(race.next<last && !section(race.next)->gate)race.next++;
    }
    int target=section(race.next)->gate?section(race.next)->gx:0;
    int error=target*16-race.lane16-race.vx*3;
    return error>8?1:error< -8?-1:0;
}
static void advance(void)
{
    if(race.finished)return;
    if(race.countdown){race.countdown--;return;}
    int dir=pilot?target_direction():(held?held:impulse);
    impulse=0;
    race.vx+=dir*6;
    race.vx-=race.vx/4;
    if(!dir&&race.vx<4&&race.vx> -4)race.vx=0;
    race.vx=clampi(race.vx,-20,20);
    race.lane16=clampi(race.lane16+race.vx,-22*16,22*16);
    const int side=race.lane16/16;
    int cruise=(side< -14||side>14)?6:9+course/2;
    if(race.boost){cruise+=5;race.boost--;}
    race.speed+=(cruise>race.speed)-(cruise<race.speed);
    int before=race.pos>>4;race.pos+=race.speed;race.ticks++;
    if(race.flash)race.flash--;
    int after=race.pos>>4;
    if(after!=before && after<ROWS && section(after)->gate){
        const struct slice *s=section(after);
        if(side>=s->gx-(int)s->half+1 && side<=s->gx+(int)s->half-1) {
            race.score++;race.boost=10;
        } else {race.missed++;race.flash=9;race.boost=0;race.speed=4;}
    }
    race.bank=clampi(race.vx/3,-7,7);
    if(race.pos>=END){race.pos=END;race.finished=1;}
}
static void paint(void)
{
    landscape(race.pos,race.lane16/16,race.bank,race.flash>5,race.boost,race.ticks);
    if(io_error)return;
    const uint16_t milk=RGB(242,248,232), mint=RGB(122,255,215),mute=RGB(157,177,203),
                   dark=RGB(21,27,49),warn=RGB(255,133,106);
    box(3,3,47,10,dark);box(3,3,2,10,race.flash?warn:mint);
    textat(8,6,courses[course],milk);
    char sc[3],clock[6];twod(race.score,sc);clock_text(race.ticks+(unsigned)race.missed*50,clock);
    box(108,3,49,10,dark);textat(112,6,sc,mint);textat(132,6,clock,milk);
    if(pilot){box(3,15,22,9,dark);textat(6,17,"AUTO",mint);}
    box(5,122,150,2,RGB(35,39,58));
    int progress=(int)((unsigned)race.pos*150u/(unsigned)END);
    if(progress)box(5,122,progress,2,mint);
    if(race.flash)box(73,121,14,2,warn);
    if(race.countdown){
        char n[2]={(char)('0'+(race.countdown+24)/25),0};
        box(74,29,13,11,dark);textat(79,32,n,milk);
    }
    if(race.finished){
        box(45,38,70,38,dark);box(45,38,70,2,mint);textat(52,46,"FINISH",milk);
        textat(52,56,"GATES",mute);textat(81,56,sc,mint);textat(52,66,clock,milk);
    }
}
#ifndef SLALOM_NATIVE_TEST
static int direction(unsigned key)
{
    if(key=='4'||key==0x134||key==VITA_LEFT||key==VITA_UP)return -1;
    if(key=='6'||key==0x136||key==VITA_RIGHT||key==VITA_DOWN)return 1;
    return 0;
}
static void fail(const char *s){err_text("slalom: ");err_text(s);sys_exit(1);}
__attribute__((noreturn)) void _start(int argc,char **argv,char **envp)
{
    env_init(envp);
    int c=0;
    for(int i=1;i<argc;i++){
        if(str_eq(argv[i],"--version")||str_eq(argv[i],"-V")){put("slalom 1.0.0");sys_exit(0);}
        if(cli_info("slalom",argv[i],"slalom [--auto] [--course 1..6]\n4/6 steer, OK skips countdown/boosts, left softkey changes pilot, right softkey exits. Missing a gate costs two seconds.",1))sys_exit(0);
        if(str_eq(argv[i],"--auto"))pilot=1;
        else if(str_eq(argv[i],"--course") && i+1<argc){
            const char *v=argv[++i];
            if(*v<'1'||*v>'6'||v[1]){err_text("slalom: course 1..6");sys_exit(2);}
            c=*v-'1';
        } else {err_text("usage: slalom [--auto] [--course 1..6]");sys_exit(2);}
    }
    int fb=display_open("slalom");
    if(fb<0)sys_exit(1);
    int input=sys_open("/dev/input0",O_RDONLY);
    if(input<0){put_err(input);sys_exit(1);}
    if(!open_atlas(argc?argv[0]:0) || !new_race(c))fail("course atlas unavailable");
    paint();
    if(io_error || sys_write(fb,fbmem,sizeof fbmem)!=FB_BYTES)fail("could not present course");
    struct input_event e;
    unsigned last=0;int have_time=0,done_ticks=0;
    while(sys_read(input,&e,sizeof e)==sizeof e){
        int d=direction(e.key);
        if(e.type==INPUT_PRESS){
            if(e.key==VITA_SOFT_RIGHT||e.key=='*')sys_exit(0);
            if(e.key==VITA_SOFT_LEFT){pilot=!pilot;held=impulse=0;race.next=0;}
            else if(e.key==VITA_OK||e.key=='#'||e.key=='5'||e.key==0x135){
                if(race.finished){if(!new_race((course+1)%COURSES))fail("next course read failed");done_ticks=0;}
                else if(race.countdown)race.countdown=0;
                else if(!race.boost && race.speed>=9)race.boost=8;
            } else if(d && !pilot){
                impulse=d;
                if(e.key=='4'||e.key=='6'||e.key==0x134||e.key==0x136){held=d;held_key=e.key;}
            }
        } else if(e.type==INPUT_DROPPED){held=impulse=0;}
        else if(e.type==INPUT_RELEASE && e.key==held_key){held=0;}
        else if(e.type==INPUT_TICK){
            /* Cap catch-up after suspensions, but preserve real game time for normal jitter. */
            unsigned diff=have_time?e.ms-last:40u;have_time=1;
            if(diff>160u)diff=160u;
            unsigned steps=diff/40u;
            if(!steps)continue;
            last=e.ms-diff%40u;
            while(steps--)advance();
            if(pilot && race.finished && ++done_ticks>=50){
                if(!new_race((course+1)%COURSES))fail("next course read failed");done_ticks=0;
            } else if(race.finished && done_ticks>1 && !pilot)continue;
            else if(race.finished&&!pilot)done_ticks++;
            paint();
            if(io_error)fail("terrain read failed");
            if(sys_write(fb,fbmem,sizeof fbmem)!=FB_BYTES)fail("frame write failed");
        }
    }
    fail("input closed");__builtin_unreachable();
}
#endif
