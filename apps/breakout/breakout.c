#include "cli.h"
#include "pios/bin.h"
#include "graphics.h"
#include "pios/input.h"
#include "pios/keys.h"

#include "game.h"

#define BREAKOUT_VERSION "1.6.0"
PIOS_PACKAGE_VERSION(BREAKOUT_VERSION);

static uint16_t pixels[FB_HEIGHT][FB_WIDTH];
static int automatic, stress, held, tap;
static uint32_t workload = 0x9e3779b9u;

#define RGB(r,g,b) ((uint16_t)((((r)>>3)<<11)|(((g)>>2)<<5)|((b)>>3)))
#define INK RGB(232,242,255)
#define MUTE RGB(137,165,204)
#define ACCENT RGB(91,236,212)

static void box(int x, int y, int w, int h, uint16_t color)
{
    int right=clamp(x+w,0,FB_WIDTH), bottom=clamp(y+h,0,FB_HEIGHT);
    for (int j=clamp(y,0,FB_HEIGHT); j<bottom; ++j)
        for (int i=clamp(x,0,FB_WIDTH); i<right; ++i) pixels[j][i]=color;
}

static void pill(int x, int y, int w, int h, uint16_t color)
{
    box(x+1,y,w-2,h,color);
    box(x,y+1,w,h-2,color);
}

/* Five rows, three bits per row. */
#define G(a,b,c,d,e) (((a)<<12)|((b)<<9)|((c)<<6)|((d)<<3)|(e))
static const uint16_t letters[] = {
    G(2,5,7,5,5), G(6,5,6,5,6), G(3,4,4,4,3), G(6,5,5,5,6),
    G(7,4,6,4,7), G(7,4,6,4,4), G(3,4,5,5,3), G(5,5,7,5,5),
    G(7,2,2,2,7), G(1,1,1,5,2), G(5,5,6,5,5), G(4,4,4,4,7),
    G(5,7,7,5,5), G(5,7,7,7,5), G(2,5,5,5,2), G(6,5,6,4,4),
    G(2,5,5,7,3), G(6,5,6,5,5), G(3,4,2,1,6), G(7,2,2,2,2),
    G(5,5,5,5,7), G(5,5,5,5,2), G(5,5,7,7,5), G(5,5,2,5,5),
    G(5,5,2,2,2), G(7,1,2,4,7)
};
static const uint16_t digits[] = {
    G(7,5,5,5,7), G(2,6,2,2,7), G(6,1,7,4,7), G(6,1,3,1,6), G(5,5,7,1,1),
    G(7,4,6,1,6), G(3,4,7,5,7), G(7,1,2,2,2), G(7,5,7,5,7), G(7,5,7,1,6)
};
static void label(int x,int y,const char *s,int scale,uint16_t color)
{
    for (;*s;++s,x+=4*scale) {
        unsigned g=*s>='A' && *s<='Z' ? letters[*s-'A'] :
                   *s>='0' && *s<='9' ? digits[*s-'0'] : 0;
        for (int j=0;j<5;++j)
            for (int i=0;i<3;++i)
                if (g & (1u << (14-3*j-i))) box(x+i*scale,y+j*scale,scale,scale,color);
    }
}
static void center(int y,const char *s,int scale,uint16_t color)
{
    int n=0;
    while(s[n]) ++n;
    label((FB_WIDTH-(4*n-1)*scale)/2,y,s,scale,color);
}

static uint16_t power_color(enum power k)
{
    static const uint16_t colors[]={0,RGB(67,222,168),RGB(242,148,70),
        RGB(177,139,254),RGB(251,108,142),RGB(66,184,251),RGB(241,209,88),RGB(234,105,221)};
    return colors[k];
}

enum { STEP_MS=40, MAX_CATCHUP_MS=STEP_MS*4 };
struct motion {
    int pad;
    struct ball balls[BALL_MAX];
    struct pickup drops[DROP_MAX];
    enum phase phase;
};
struct raster {
    int pad, x[BALL_MAX], y[BALL_MAX], drop_y[DROP_MAX];
    int pad_width, phase, score, lives, stage, style;
    unsigned revision;
};

static void sample_motion(struct motion *pose)
{
    pose->pad=pad;
    pose->phase=phase;
    for(unsigned i=0;i<BALL_MAX;++i) pose->balls[i]=balls[i];
    for(unsigned i=0;i<DROP_MAX;++i) pose->drops[i]=drops[i];
}

static int blend(int before,int after,unsigned ms)
{
    int gap=after-before;
    unsigned portion=(unsigned)abs_int(gap)*ms/STEP_MS;
    return before+(gap<0?-(int)portion:(int)portion);
}

static void raster_at(struct raster *out,const struct motion *from,unsigned ms)
{
    int interpolate=from && from->phase==phase;
    out->pad=interpolate?blend(from->pad,pad,ms):pad;
    out->pad=clamp(out->pad,X0+1,right_limit());
    for(unsigned i=0;i<BALL_MAX;++i) {
        out->x[i]=out->y[i]=-1;
        if(!balls[i].active || (phase!=READY && phase!=PLAY)) continue;
        int x=balls[i].x,y=balls[i].y;
        if(interpolate && from->balls[i].active) {
            x=blend(from->balls[i].x,x,ms);
            y=blend(from->balls[i].y,y,ms);
        }
        out->x[i]=x>>4; out->y[i]=y>>4;
    }
    for(unsigned i=0;i<DROP_MAX;++i) {
        out->drop_y[i]=-1;
        if(!drops[i].kind) continue;
        int y=drops[i].y;
        if(interpolate && from->drops[i].kind==drops[i].kind &&
           from->drops[i].x==drops[i].x)
            y=blend(from->drops[i].y,y,ms);
        out->drop_y[i]=y;
    }
    out->pad_width=pad_width; out->phase=phase; out->score=score; out->lives=lives;
    out->stage=(int)stage; out->revision=revision;
    out->style=(!!wide)|(!!turbo<<1)|(!!pierce<<2)|(!!slow<<3)|(!!guard<<4)|(automatic<<5);
}

static int same_raster(const struct raster *a,const struct raster *b)
{
    if(a->pad!=b->pad || a->pad_width!=b->pad_width || a->phase!=b->phase ||
       a->score!=b->score || a->lives!=b->lives || a->stage!=b->stage ||
       a->style!=b->style || a->revision!=b->revision) return 0;
    for(unsigned i=0;i<BALL_MAX;++i)
        if(a->x[i]!=b->x[i] || a->y[i]!=b->y[i]) return 0;
    for(unsigned i=0;i<DROP_MAX;++i)
        if(a->drop_y[i]!=b->drop_y[i]) return 0;
    return 1;
}

static void paint(const struct raster *view)
{
    static const uint16_t shades[]={RGB(241,104,143),RGB(251,170,82),RGB(117,143,247),RGB(67,213,185)};
    static const uint16_t glints[]={RGB(255,176,204),RGB(255,214,161),RGB(181,187,255),RGB(144,245,227)};
    static const uint8_t tint[]={0,2,4,1,3,5,2,4,1,5};
    int tone=tint[stage];
    for(int y=0;y<FB_HEIGHT;++y)
        box(0,y,FB_WIDTH,1,RGB(11+tone,16+(y>>3),31+tone+(y>>2)));
    /* A low-contrast sky behind the board keeps the silhouette legible. */
    for(int i=0;i<18;++i)
        box(8+((i*53+tone*11)&127),14+((i*37+tone*9)&95),1,1,RGB(54,71,104));

    char points[5], level[4]="L00";
    unsigned n=(unsigned)score;
    for(int i=3;i>=0;--i,n/=10) points[i]=(char)('0'+n%10);
    points[4]=0;
    label(5,3,points,1,INK);
    unsigned number=stage+1;
    level[1]=(char)('0'+number/10); level[2]=(char)('0'+number%10);
    label(31,3,level,1,MUTE);
    if(automatic) center(3,stress?"STRESS":"AUTO",1,ACCENT);
    for(int i=0;i<START_LIVES;++i)
        pill(123+6*i,3,5,5,i<lives?ACCENT:RGB(44,56,83));

    box(X0-1,TOP-1,X1-X0+2,1,RGB(61,83,115));
    box(X0-1,TOP,1,FB_HEIGHT-TOP,RGB(52,70,105));
    box(X1,TOP,1,FB_HEIGHT-TOP,RGB(52,70,105));
    if(guard) box(5,FB_HEIGHT-2,150,1,power_color(GUARD));
    for (int row=0;row<ROWS;++row) {
        for (int col=0;col<COLS;++col) {
            int tile=tiles[row*COLS+col];
            if(!tile) continue;
            int x=6+19*col,y=BRICK_TOP+BRICK_STEP_Y*row;
            pill(x,y+1,17,7,RGB(5,10,24));
            if(tile==STEEL) {
                pill(x,y,17,7,RGB(78,92,120));
                box(x+2,y+1,13,1,RGB(173,187,208));
                box(x+3,y+3,2,2,RGB(214,227,239));
                box(x+12,y+3,2,2,RGB(214,227,239));
            } else if(tile==ARMOR || tile==CRACKED) {
                pill(x,y,17,7,tile==ARMOR?RGB(223,158,77):RGB(137,74,60));
                box(x+2,y+1,13,1,tile==ARMOR?RGB(255,220,147):RGB(224,132,100));
                box(x+5,y+3,3,2,RGB(255,228,161));
                if(tile==ARMOR) box(x+9,y+3,3,2,RGB(255,228,161));
                else box(x+10,y+2,1,4,RGB(71,41,47));
            } else {
                pill(x,y,17,7,shades[tile-1]);
                box(x+2,y+1,13,1,glints[tile-1]);
                box(x+2,y+5,13,1,RGB(85,103,145));
            }
        }
    }
    static const char glyphs[]=" EFMPSGL";
    for(unsigned i=0;i<DROP_MAX;++i) {
        if(!drops[i].kind) continue;
        int x=drops[i].x,y=view->drop_y[i];
        char sig[2]={glyphs[drops[i].kind],0};
        pill(x-6,y-3,13,8,RGB(8,14,29));
        pill(x-6,y-4,13,8,power_color(drops[i].kind));
        label(x-1,y-2,sig,1,RGB(9,19,33));
    }
    uint16_t bat=turbo?power_color(TURBO):wide?power_color(WIDE):ACCENT;
    pill(view->pad,PAD_Y+2,pad_width,5,RGB(6,12,27));
    pill(view->pad,PAD_Y,pad_width,5,bat);
    box(view->pad+3,PAD_Y+1,pad_width-6,1,RGB(194,255,246));
    if(phase==PLAY || phase==READY) {
        for(unsigned i=0;i<BALL_MAX;++i) {
            if(view->x[i]<0) continue;
            int x=view->x[i]-2,y=view->y[i]-2;
            pill(x,y,5,5,pierce?power_color(PIERCE):slow?power_color(SLOW):INK);
        }
    } else {
        pill(37,72,86,20,RGB(6,12,28));
        pill(37,70,86,20,RGB(52,77,113));
        pill(38,71,84,18,RGB(20,30,51));
        center(75,phase==LOST?"GAME OVER":phase==WIN?"ALL CLEAR":"CLEARED",2,INK);
    }
}

/* Extra integer ALU work with bounded batches: deliver input and frames
 * between batches. Independent of the bot so normal Auto stays lightweight. */
static void stress_batch(void)
{
    uint32_t x=workload;
    for(unsigned i=0;i<(1u<<18);++i) {
        x^=x<<13;
        x^=x>>17;
        x^=x<<5;
        x=x*0x85ebca6bu+i;
    }
    __asm__ volatile("" : "+r"(x));
    workload=x;
}

static int direction(unsigned key)
{
    if(key=='4' || key==0x134 || key==VITA_LEFT || key==VITA_UP) return -1;
    if(key=='6' || key==0x136 || key==VITA_RIGHT || key==VITA_DOWN) return 1;
    return 0;
}

static void handle_input(const struct input_event *e,unsigned *key,int verbose)
{
    int d=direction(e->key);
    if(e->type==INPUT_PRESS) {
        if(e->key==VITA_SOFT_RIGHT || e->key=='*') {
            if(verbose) err_text("breakout: exiting\n");
            sys_exit(0);
        }
        if(e->key==VITA_SOFT_LEFT) { automatic=!automatic; held=tap=0; ++revision; dirty=1; }
        else if(e->key==VITA_OK || e->key=='#' || e->key=='5' || e->key==0x135) ok();
        else if(d && !automatic) {
            tap=d;
            /* Real digits report hold/release; emulator arrows also work. */
            if(e->key=='4' || e->key=='6') { held=d; *key=e->key; }
        }
    } else if(e->type==INPUT_DROPPED) {
        if(verbose) err_text("breakout: input events dropped\n");
        held=tap=0;
    } else if(e->type==INPUT_RELEASE && e->key==*key) held=0;
}

static void simulate(void)
{
    int steering=automatic?auto_input():(held?held:tap);
    tap=0;
    steer(steering);
    advance();
}

static void present(int fb,const struct raster *pose)
{
    paint(pose);
    if(sys_write(fb,pixels,sizeof pixels)!=FB_BYTES) {
        err_text("breakout: frame write failed");
        sys_exit(1);
    }
    dirty=0;
}

static int legacy_loop(int fb,int input,int verbose,struct input_poll *first,int queued)
{
    unsigned key=0;
    int seeded=0;
    struct input_event e;
    while(queued || sys_read(input,&e,sizeof e)==sizeof e) {
        if(queued) { e=first->event; queued=0; }
        if(!seeded) { if(e.ms) seed=e.ms; seeded=1; }
        if(e.type==INPUT_TICK) {
            simulate();
            if(dirty) {
                struct raster view;
                raster_at(&view,0,STEP_MS);
                present(fb,&view);
            }
            if(automatic && stress) stress_batch();
        } else handle_input(&e,&key,verbose);
    }
    return 1;
}

static int live_loop(int fb,int input,int verbose,struct input_poll poll,int rc,
                     const struct raster *on_screen)
{
    struct raster slots[2];
    unsigned next=0;
    struct motion from;
    sample_motion(&from);
    unsigned elapsed=0, last=poll.now_ms, key=0;
    if(last) seed=last;
    for(;;) {
        unsigned now=poll.now_ms;
        /* Device events are independent of render/physics timing. */
        for(unsigned n=0;rc>0 && n<32;++n) {
            if(poll.event.type!=INPUT_TICK) handle_input(&poll.event,&key,verbose);
            rc=sys_ioctl(input,INPUTIO_POLL,&poll);
            if(rc<0) return 1;
        }
        unsigned delta=now-last;
        last=now;
        elapsed+=delta>MAX_CATCHUP_MS ? MAX_CATCHUP_MS : delta;
        while(elapsed>=STEP_MS) {
            sample_motion(&from);
            simulate();
            elapsed-=STEP_MS;
        }
        struct raster *view=&slots[next];
        raster_at(view,&from,elapsed);
        if(!same_raster(view,on_screen)) {
            present(fb,view);
            on_screen=view;
            next^=1;
        }
        if(automatic && stress) stress_batch();

        /* Always hand control back to the scheduler. With no movement,
         * wait for input instead of keeping a static screen busy. */
        if(!automatic && phase!=PLAY && !held && !tap &&
           from.pad==pad && !rc) {
            struct input_event evt;
            do {
                if(sys_read(input,&evt,sizeof evt)!=sizeof evt) return 1;
            } while(evt.type==INPUT_TICK);
            handle_input(&evt,&key,verbose);
            rc=sys_ioctl(input,INPUTIO_POLL,&poll);
            if(rc<0) return 1;
            last=poll.now_ms;
            elapsed=STEP_MS; /* Serve/move immediately after waking. */
            continue;
        }
        svc3(SYS_YIELD,0,0,0);
        if(!rc) rc=sys_ioctl(input,INPUTIO_POLL,&poll);
        if(rc<0) return 1;
    }
}

__attribute__((noreturn)) void _start(int argc,char **argv,char **envp)
{
    env_init(envp);
    if(argc==2 && (str_eq(argv[1],"--version") || str_eq(argv[1],"-V"))) {
        put("breakout " BREAKOUT_VERSION);
        sys_exit(0);
    }
    if(argc==2 && cli_info("breakout",argv[1],"breakout [--auto | --stress] [--verbose]\n4/6 move, OK serves, left softkey toggles Auto.",1)) sys_exit(0);
    int verbose=0;
    for(int i=1;i<argc;i++) {
        if(str_eq(argv[i],"--verbose")) verbose=1;
        else if(!automatic && str_eq(argv[i],"--auto")) automatic=1;
        else if(!automatic && str_eq(argv[i],"--stress")) automatic=stress=1;
        else { err_text("usage: breakout [--auto | --stress] [--verbose]"); sys_exit(2); }
    }
    int fb=display_open("breakout");
    if(fb<0) sys_exit(1);
    int input=sys_open("/dev/input0",O_RDONLY);
    if(input<0) { put_err(input); sys_exit(1); }

    if(verbose) err_text("breakout: opened :0 and input0\n");
    new_game();
    struct input_poll poll={0};
    int rc=sys_ioctl(input,INPUTIO_POLL,&poll);
    int immediate=rc>=0 && sys_ioctl(fb,FBIO_IMMEDIATE,(void *)1)==0;
    struct raster initial;
    raster_at(&initial,0,STEP_MS);
    present(fb,&initial);
    if(immediate) {
        if(verbose) err_text("breakout: presentation uncapped\n");
        sys_exit(live_loop(fb,input,verbose,poll,rc,&initial));
    }
    if(verbose) err_text("breakout: legacy display timing\n");
    sys_exit(legacy_loop(fb,input,verbose,&poll,rc>0));
}
