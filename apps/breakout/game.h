#pragma once
#include <stdint.h>
#include "stages.h"

enum { X0=4, X1=156, TOP=12, PAD_Y=119, PAD_BASE=28, COLS=8, ROWS=6, Q=16 };
enum { BRICK_TOP=16, BRICK_STEP_Y=9, BALL_MAX=3, DROP_MAX=3,
       BAT_NORMAL=8, BAT_TURBO=12, EFFECT_TICKS=225, START_LIVES=5 };
enum phase { READY, PLAY, LOST, CLEAR, WIN };
enum tile { EMPTY, RED, AMBER, BLUE, JADE, ARMOR, CRACKED, STEEL };
enum power { NO_POWER, WIDE, TURBO, MULTI, PIERCE, SLOW, GUARD, LIFE };

struct ball { int x,y,dx,dy; unsigned steel_hits; int active; };
struct pickup { int x,y; enum power kind; };
static struct ball balls[BALL_MAX];
static struct pickup drops[DROP_MAX];
static uint8_t tiles[ROWS*COLS];
static unsigned stage, remaining, broken, ticks;
static int plan[BALL_MAX];
static unsigned plan_epoch[BALL_MAX], revision;
static uint32_t seed=0x7ac23db5u;
static int pad, pad_width, lives, score, dirty;
static unsigned wide, turbo, pierce, slow, guard;
static enum phase phase;

static int clamp(int v,int lo,int hi) { return v<lo?lo:v>hi?hi:v; }
static int abs_int(int x) { return x<0?-x:x; }
static int right_limit(void) { return X1-pad_width-1; }
static int paddle_step(void) { return turbo ? BAT_TURBO : BAT_NORMAL; }
static int speed(void) { return 26+(int)stage*2; }
static int center_x(void) { return pad+pad_width/2; }

static uint32_t random_word(void)
{
    seed^=seed<<13; seed^=seed>>17; seed^=seed<<5;
    return seed;
}

static void width(int w)
{
    int c=center_x();
    pad_width=w;
    pad=clamp(c-w/2,X0+1,right_limit());
}

static void clear_effects(void)
{
    wide=turbo=pierce=slow=guard=0;
    pad_width=PAD_BASE;
    for(unsigned i=0;i<DROP_MAX;++i) drops[i].kind=NO_POWER;
}

static void serve(void)
{
    phase=READY;
    for(unsigned i=0;i<BALL_MAX;++i) { balls[i].active=0; plan[i]=-1; }
    ++revision;
    balls[0]=(struct ball){center_x()*Q,(PAD_Y-4)*Q,0,0,0,1};
    dirty=1;
}

static void board(void)
{
    clear_effects();
    pad=(FB_WIDTH-PAD_BASE)/2;
    broken=remaining=ticks=0;
    for(unsigned r=0;r<ROWS;++r) {
        for(unsigned c=0;c<COLS;++c) {
            char s=stages[stage][r][c];
            enum tile t=s=='#'?STEEL:s=='A'?ARMOR:s=='.'?EMPTY:(enum tile)(s-'0');
            tiles[r*COLS+c]=(uint8_t)t;
            if(t && t!=STEEL) ++remaining;
        }
    }
    serve();
}

static void new_game(void)
{
    stage=0; lives=START_LIVES; score=0; board();
}

/* The only movement command: manual and Auto both choose left, idle or
 * right once per tick. Same maximum displacement and exact end stops. */
static void steer(int direction)
{
    int d=(direction>0)-(direction<0);
    int dest=clamp(pad+d*paddle_step(),X0+1,right_limit());
    if(dest==pad) return;
    pad=dest;
    if(phase==READY) balls[0].x=center_x()*Q;
    dirty=1;
}

static void flight_step(struct ball *b)
{
    b->x+=b->dx; b->y+=b->dy;
    if(b->x<(X0+2)*Q || b->x>(X1-3)*Q) {
        b->x=clamp(b->x,(X0+2)*Q,(X1-3)*Q);
        b->dx=-b->dx;
    }
    if(b->y<(TOP+2)*Q) { b->y=(TOP+2)*Q; b->dy=-b->dy; }
}

static int strike(struct ball *b,int ox,int oy,int through)
{
    for(int r=0;r<ROWS;++r) {
        int t=(BRICK_TOP+BRICK_STEP_Y*r-1)*Q, bottom=t+8*Q;
        if(b->y<t || b->y>bottom) continue;
        for(int c=0;c<COLS;++c) {
            int j=r*COLS+c,tile=tiles[j];
            if(!tile) continue;
            int l=(6+19*c-2)*Q, right=l+18*Q;
            if(b->x<l || b->x>right) continue;
            if(through && tile<=JADE) return j;
            if(oy<t || oy>bottom) {
                b->y=oy<t ? t-1 : bottom+1;
                b->dy=-b->dy;
            } else if(ox<l || ox>right) {
                b->x=clamp(ox<l?l-1:right+1,(X0+2)*Q,(X1-3)*Q);
                b->dx=-b->dx;
            } else continue;
            if(tile==STEEL) {
                unsigned hits=++b->steel_hits;
                if(hits>=3) {
                    b->dx=(b->dx<0?-1:1)*(10+(int)((hits*13u)&15u));
                    b->dy=(b->dy<0?-1:1)*(26+(int)((hits*7u)&15u));
                }
            } else b->steel_hits=0;
            return j;
        }
    }
    return -1;
}

static void spawn_drop(unsigned j)
{
    static const enum power bag[]={WIDE,TURBO,MULTI,PIERCE,SLOW,GUARD,MULTI,WIDE,
                                  TURBO,PIERCE,SLOW,GUARD,WIDE,MULTI,PIERCE,LIFE};
    /* Openers guarantee a few useful capsules; afterward mix effects using
     * the seed. No random assignment ever changes the stage's geometry. */
    if(broken&3u) return;
    for(unsigned n=0;n<DROP_MAX;++n) {
        if(drops[n].kind) continue;
        unsigned i=stage==0 && broken<=12 ? ((broken>>2)-1)*2 : random_word()&15u;
        drops[n]=(struct pickup){13+19*(int)(j%COLS),BRICK_TOP+BRICK_STEP_Y*(int)(j/COLS)+3,bag[i]};
        return;
    }
}

static void damage(unsigned j)
{
    int tile=tiles[j];
    if(tile==STEEL || tile==EMPTY) return;
    ++revision;
    if(tile==ARMOR) { tiles[j]=CRACKED; score=clamp(score+5,0,9999); return; }
    tiles[j]=EMPTY;
    score=clamp(score+(tile==CRACKED?20:10),0,9999);
    ++broken;
    if(!--remaining) phase=stage+1==STAGE_COUNT?WIN:CLEAR;
    else spawn_drop(j);
}

static void activate(enum power k)
{
    ++revision;
    switch(k) {
    case WIDE: width(44); wide=EFFECT_TICKS; break;
    case TURBO: turbo=EFFECT_TICKS; break;
    case PIERCE: pierce=EFFECT_TICKS; break;
    case SLOW: slow=EFFECT_TICKS; break;
    case GUARD: guard=1; break;
    case LIFE: if(lives<START_LIVES) ++lives; break;
    case MULTI: {
        unsigned primary=0;
        while(primary<BALL_MAX && !balls[primary].active) ++primary;
        if(primary==BALL_MAX) break;
        for(unsigned i=0;i<BALL_MAX;++i) {
            if(balls[i].active) continue;
            balls[i]=balls[primary];
            balls[i].dx=i&1u ? -19 : 23;
            if(balls[i].dx==balls[primary].dx) balls[i].dx=-balls[i].dx;
        }
        break;
    }
    default: break;
    }
}

static int return_dx(int x,int paddle)
{
    int half=pad_width/2;
    int aim=(x>>4)-paddle-half;
    int mag=clamp((int)((unsigned)abs_int(aim)*28u/(unsigned)half),0,29);
    int dx=aim<0?-mag:mag;
    return dx>-8 && dx<8 ? (aim<0?-8:8):dx;
}

static void advance(void)
{
    if(phase!=PLAY) return;
    ++ticks;
    if(wide && !--wide) { width(PAD_BASE); ++revision; }
    if(turbo && !--turbo) ++revision;
    if(pierce) --pierce;
    if(slow) --slow;

    for(unsigned i=0;i<DROP_MAX;++i) {
        struct pickup *d=&drops[i];
        if(!d->kind) continue;
        int old=d->y;
        d->y+=2;
        if(old<PAD_Y && d->y>=PAD_Y && d->x>=pad-3 && d->x<=pad+pad_width+3) {
            activate(d->kind); d->kind=NO_POWER;
        } else if(d->y>=FB_HEIGHT+3) d->kind=NO_POWER;
    }
    int steps=slow && (ticks&1u)?1:2;
    for(unsigned i=0;i<BALL_MAX && phase==PLAY;++i) {
        struct ball *b=&balls[i];
        for(int sub=0;sub<steps && b->active && phase==PLAY;++sub) {
            int ox=b->x,oy=b->y;
            flight_step(b);
            if(b->dy>0 && oy<=(PAD_Y-2)*Q && b->y>=(PAD_Y-2)*Q &&
               b->x>=(pad-2)*Q && b->x<=(pad+pad_width+1)*Q) {
                b->dx=return_dx(b->x,pad);
                b->y=(PAD_Y-2)*Q;
                b->dy=-b->dy;
                b->steel_hits=0;
                plan[i]=-1;
            }
            int j=strike(b,ox,oy,pierce!=0);
            if(j>=0) damage((unsigned)j);
            if(b->y>=FB_HEIGHT*Q) {
                if(guard) { guard=0; b->y=(FB_HEIGHT-2)*Q; b->dy=-b->dy; }
                else b->active=0;
            }
        }
    }
    if(phase==PLAY && !balls[0].active && !balls[1].active && !balls[2].active) {
        if(--lives) {
            clear_effects();
            pad=(FB_WIDTH-PAD_BASE)/2;
            serve();
        } else phase=LOST;
    }
    dirty=1;
}

/* Manual and Auto share the exact same server and stage transition. */
static void ok(void)
{
    if(phase==LOST || phase==WIN) new_game();
    else if(phase==CLEAR) { ++stage; board(); }
    else if(phase==READY) {
        phase=PLAY;
        balls[0].dx=16;
        balls[0].dy=-speed();
    }
    dirty=1;
}

/* After leaving the bricks, a descending ball's landing is predictable.
 * Evaluate only reachable positions on the same control grid as the player. */
static int shot_score(struct ball b)
{
    for(int n=0;n<176;++n) {
        int ox=b.x,oy=b.y;
        flight_step(&b);
        int j=strike(&b,ox,oy,0);
        if(j>=0 && tiles[j]!=STEEL) return 1000-n;
        if(b.y>=(PAD_Y-2)*Q && b.dy>0) break;
    }
    return 0;
}

static int aim_for(struct ball b,unsigned moves)
{
    int step=paddle_step(), best=-1, dest=-1;
    int range=moves>18?18:(int)moves;
    for(int k=-range;k<=range;++k) {
        int pos=clamp(pad+k*step,X0+1,right_limit());
        if(b.x<(pos-2)*Q || b.x>(pos+pad_width+1)*Q) continue;
        int vx=return_dx(b.x,pos);
        struct ball trial={b.x,(PAD_Y-2)*Q,vx,-b.dy,0,1};
        int merit=shot_score(trial)*32;
        if(merit) merit+=16-abs_int(k);
        else merit=(int)(((unsigned)pos*7u+ticks/12u)&15u);
        if(merit>best) { best=merit; dest=pos; }
    }
    return dest;
}

static int act_toward(int x)
{
    int d=x-pad;
    return abs_int(d)*2<paddle_step()?0:d>0?1:-1;
}

static int auto_input(void)
{
    if(phase!=PLAY) { ok(); return 0; }
    int earliest=200, tracking=center_x(), mindist=200, desired=pad;
    for(unsigned i=0;i<BALL_MAX;++i) {
        struct ball land=balls[i];
        if(!land.active) continue;
        int dist=abs_int((land.x>>4)-center_x());
        if(dist<mindist) { tracking=land.x>>4; mindist=dist; }
        if(land.dy<=0 || land.y<=(BRICK_TOP+BRICK_STEP_Y*(ROWS-1)+7)*Q ||
           land.y>(PAD_Y-2)*Q) continue;
        int steps=0;
        while(land.y<(PAD_Y-2)*Q) { flight_step(&land); ++steps; }
        int arrival=(steps+1)/2;
        if(slow) arrival=arrival+(arrival+2)/3;
        if(arrival>=earliest) continue;
        unsigned moves=arrival ? (unsigned)arrival : 1u;
        if(plan_epoch[i]!=revision || plan[i]<0 ||
           abs_int(plan[i]-pad)>(int)moves*paddle_step() ||
           land.x<(plan[i]-2)*Q || land.x>(plan[i]+pad_width+1)*Q) {
            plan[i]=aim_for(land,moves);
            plan_epoch[i]=revision;
        }
        int target=plan[i];
        if(target>=0) { earliest=arrival; desired=target; }
        else if(earliest==200) tracking=land.x>>4;
    }
    if(earliest==200) {
        for(unsigned i=0;i<DROP_MAX;++i) {
            if(drops[i].kind && drops[i].y>=PAD_Y-35 && drops[i].y<PAD_Y)
                return act_toward(drops[i].x-pad_width/2);
        }
        return act_toward(tracking-pad_width/2);
    }
    return desired>pad?1:desired<pad?-1:0;
}
