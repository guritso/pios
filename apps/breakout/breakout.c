#include "cli.h"
#include "pios/bin.h"
#include "graphics.h"
#include "pios/input.h"
#include "pios/keys.h"

#include "game.h"

#define BREAKOUT_VERSION "1.5.0"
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

static void paint(void)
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
    for(int i=0;i<5;++i)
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
        int x=drops[i].x,y=drops[i].y;
        char sig[2]={glyphs[drops[i].kind],0};
        pill(x-6,y-3,13,8,RGB(8,14,29));
        pill(x-6,y-4,13,8,power_color(drops[i].kind));
        label(x-1,y-2,sig,1,RGB(9,19,33));
    }
    uint16_t bat=turbo?power_color(TURBO):wide?power_color(WIDE):ACCENT;
    pill(pad,PAD_Y+2,pad_width,5,RGB(6,12,27));
    pill(pad,PAD_Y,pad_width,5,bat);
    box(pad+3,PAD_Y+1,pad_width-6,1,RGB(194,255,246));
    if(phase==PLAY || phase==READY) {
        for(unsigned i=0;i<BALL_MAX;++i) {
            if(!balls[i].active) continue;
            int x=(balls[i].x>>4)-2,y=(balls[i].y>>4)-2;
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
    lives=3; board(); paint();
    if(sys_write(fb,pixels,sizeof pixels)!=FB_BYTES) { err_text("breakout: frame write failed"); sys_exit(1); }
    unsigned key=0;
    int seeded=0;
    struct input_event e;
    while(sys_read(input,&e,sizeof e)==sizeof e) {
        if(!seeded) { if(e.ms) seed=e.ms; seeded=1; }
        int d=direction(e.key);
        if(e.type==INPUT_PRESS) {
            if(e.key==VITA_SOFT_RIGHT || e.key=='*') {
                if(verbose) err_text("breakout: exiting\n");
                sys_exit(0);
            }
            if(e.key==VITA_SOFT_LEFT) { automatic=!automatic; held=tap=0; ++revision; dirty=1; }
            else if(e.key==VITA_OK || e.key=='#' || e.key=='5' || e.key==0x135) ok();
            else if(d && !automatic) {
                tap=d;
                /* The emulator's arrows synthesize presses; real keypad
                 * digits also deliver release and can be held. */
                if(e.key=='4' || e.key=='6') { held=d; key=e.key; }
            }
        } else if(e.type==INPUT_DROPPED) {
            if(verbose) err_text("breakout: input events dropped\n");
            held=tap=0;
        } else if(e.type==INPUT_RELEASE && e.key==key) {
            held=0;
        } else if(e.type==INPUT_TICK) {
            int steering=automatic?auto_input():(held?held:tap);
            tap=0;
            steer(steering);
            advance();
            if(dirty) {
                paint();
                if(sys_write(fb,pixels,sizeof pixels)!=FB_BYTES) { err_text("breakout: frame write failed"); sys_exit(1); }
                dirty=0;
            }
            if(automatic && stress) stress_batch();
        }
    }
    sys_exit(1);
}
