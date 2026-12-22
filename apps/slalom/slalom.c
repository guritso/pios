/* Slalom: fixed-point, perspective canyon racing on the PiOS framebuffer. */
#ifndef SLALOM_NATIVE_TEST
#include "cli.h"
#include "graphics.h"
#include "pios/bin.h"
#include "pios/input.h"
#include "pios/keys.h"
#define SLALOM_VERSION "1.0.1"
PIOS_PACKAGE_VERSION(SLALOM_VERSION);
#else
#include "test_abi.h"
#endif
#include "atlas.h"
#include "render.h"

enum { END=(ROWS-2)*16, COUNT=62, STEP_MS=40, MAX_CATCHUP_MS=4*STEP_MS };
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
static void paint(int pos,int lane,int lean)
{
    landscape(pos,lane,lean,race.flash>5,race.boost,race.ticks);
    if(io_error)return;
    const uint16_t milk=RGB(242,248,232), mint=RGB(122,255,215),mute=RGB(157,177,203),
                   dark=RGB(21,27,49),warn=RGB(255,133,106);
    box(3,3,47,10,dark);box(3,3,2,10,race.flash?warn:mint);
    textat(8,6,courses[course],milk);
    char sc[3],clock[6];twod(race.score,sc);clock_text(race.ticks+(unsigned)race.missed*50,clock);
    box(108,3,49,10,dark);textat(112,6,sc,mint);textat(132,6,clock,milk);
    if(pilot){box(3,15,22,9,dark);textat(6,17,"AUTO",mint);}
    box(5,122,150,2,RGB(35,39,58));
    int progress=(int)((unsigned)pos*150u/(unsigned)END);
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
static void present(int fb,int pos,int lane,int lean)
{
    paint(pos,lane,lean);
    if(io_error)fail("terrain read failed");
    if(sys_write(fb,fbmem,sizeof fbmem)!=FB_BYTES)fail("frame write failed");
}
static int handle_event(const struct input_event *e,int *done_ticks)
{
    int d=direction(e->key);
    if(e->type==INPUT_PRESS){
        if(e->key==VITA_SOFT_RIGHT||e->key=='*')sys_exit(0);
        if(e->key==VITA_SOFT_LEFT){pilot=!pilot;held=impulse=0;race.next=0;return 1;}
        if(e->key==VITA_OK||e->key=='#'||e->key=='5'||e->key==0x135){
            if(race.finished){if(!new_race((course+1)%COURSES))fail("next course read failed");*done_ticks=0;}
            else if(race.countdown)race.countdown=0;
            else if(!race.boost && race.speed>=9)race.boost=8;
            return 1;
        } else if(d && !pilot){
            impulse=d;
            if(e->key=='4'||e->key=='6'||e->key==0x134||e->key==0x136){held=d;held_key=e->key;}
        }
    } else if(e->type==INPUT_DROPPED){held=impulse=0;}
    else if(e->type==INPUT_RELEASE && e->key==held_key){held=0;}
    return 0;
}
struct view { int pos,lane16,lean; };
static struct view race_view(void)
{
    return (struct view){race.pos,race.lane16,race.bank};
}
static int step_race(int *done_ticks,struct view *from)
{
    *from=race_view();
    if(race.finished){
        if(!pilot || ++*done_ticks<50)return 0;
        if(!new_race((course+1)%COURSES))fail("next course read failed");
        *done_ticks=0;
        *from=race_view(); /* Do not interpolate between different courses. */
        return 1;
    }
    advance();
    if(race.finished)*from=race_view();
    return 1;
}
static void legacy_loop(int fb,int input,struct input_poll *poll,int queued)
{
    struct input_event e;
    unsigned last=0;
    int have_time=0,done_ticks=0;
    while(queued || sys_read(input,&e,sizeof e)==sizeof e){
        if(queued){e=poll->event;queued=0;}
        if(e.type!=INPUT_TICK){handle_event(&e,&done_ticks);continue;}
        unsigned delta=have_time?e.ms-last:STEP_MS;
        have_time=1;
        if(delta>MAX_CATCHUP_MS)delta=MAX_CATCHUP_MS;
        unsigned steps=delta/STEP_MS;
        if(!steps)continue;
        last=e.ms-delta%STEP_MS;
        struct view from;
        int dirty=0;
        while(steps--)dirty|=step_race(&done_ticks,&from);
        if(dirty)present(fb,race.pos,race.lane16/16,race.bank);
    }
}
static int blend(int a,int b,unsigned elapsed)
{
    return a+(b-a)*(int)elapsed/STEP_MS;
}
static void live_loop(int fb,int input,struct input_poll poll,int rc)
{
    struct view from=race_view(), last_view={race.pos,race.lane16/16,race.bank};
    unsigned last=poll.now_ms, elapsed=0;
    int done_ticks=0;
    for(;;){
        int dirty=0;
        for(unsigned n=0;rc>0 && n<32;n++){
            if(handle_event(&poll.event,&done_ticks)){
                if(race.countdown)from=race_view(); /* Manual course change. */
                dirty=1;
            }
            rc=sys_ioctl(input,INPUTIO_POLL,&poll);
            if(rc<0)fail("input poll failed");
        }
        unsigned delta=poll.now_ms-last;
        last=poll.now_ms;
        elapsed+=delta>MAX_CATCHUP_MS?MAX_CATCHUP_MS:delta;
        while(elapsed>=STEP_MS){
            dirty|=step_race(&done_ticks,&from);
            elapsed-=STEP_MS;
        }
        struct view now={
            blend(from.pos,race.pos,elapsed),
            blend(from.lane16,race.lane16,elapsed)/16,
            blend(from.lean,race.bank,elapsed)
        };
        if(dirty || now.pos!=last_view.pos || now.lane16!=last_view.lane16 || now.lean!=last_view.lean){
            present(fb,now.pos,now.lane16,now.lean);
            last_view=now;
        }
        /* LCD backpressure, not a target FPS, determines when to draw again.
           Always yield so input, Bluetooth and other apps can run. */
        if(!rc && (race.countdown || race.finished)){
            /* A static countdown/finish screen does not need a busy loop. */
            if(sys_read(input,&poll.event,sizeof poll.event)!=sizeof poll.event)fail("input closed");
            rc=1;
        } else {
            svc3(SYS_YIELD,0,0,0);
            if(!rc)rc=sys_ioctl(input,INPUTIO_POLL,&poll);
        }
        if(rc<0)fail("input poll failed");
    }
}
__attribute__((noreturn)) void _start(int argc,char **argv,char **envp)
{
    env_init(envp);
    int c=0;
    for(int i=1;i<argc;i++){
        if(str_eq(argv[i],"--version")||str_eq(argv[i],"-V")){put("slalom " SLALOM_VERSION);sys_exit(0);}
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
    struct input_poll poll={0};
    int rc=sys_ioctl(input,INPUTIO_POLL,&poll);
    int immediate=rc>=0 && sys_ioctl(fb,FBIO_IMMEDIATE,(void *)1)==0;
    present(fb,race.pos,race.lane16/16,race.bank);
    if(immediate)live_loop(fb,input,poll,rc);
    else legacy_loop(fb,input,&poll,rc>0);
    fail("input closed");__builtin_unreachable();
}
#endif
