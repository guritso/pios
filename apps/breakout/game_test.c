#include <assert.h>
#include <stdio.h>

enum { FB_WIDTH=160, FB_HEIGHT=128 };
#include "game.h"

static void test_layouts(void)
{
    for(stage=0;stage<STAGE_COUNT;++stage) {
        board();
        unsigned count=0;
        for(int y=0;y<ROWS;++y) for(int x=0;x<COLS;++x) {
            int pos=y*COLS+x;
            enum tile t=tiles[pos];
            assert(stages[stage][y][COLS]==0 && t<=STEEL);
            if(t==STEEL) {
                assert(stage>=5);
                assert((x && tiles[pos-1]==STEEL) || (x+1<COLS && tiles[pos+1]==STEEL) ||
                       (y && tiles[pos-COLS]==STEEL) || (y+1<ROWS && tiles[pos+COLS]==STEEL));
            } else count+=t!=EMPTY;
        }
        assert(count==remaining && count>=10);
    }
}

static void test_powerups(void)
{
    stage=0; lives=3; board(); ok();
    int x=center_x();
    activate(WIDE); assert(pad_width==44 && center_x()==x);
    wide=1; advance(); assert(pad_width==PAD_BASE && !wide);
    activate(TURBO);
    int old=pad; steer(1); assert(pad-old==BAT_TURBO);
    turbo=0; old=pad; steer(-1); assert(old-pad==BAT_NORMAL);
    activate(MULTI);
    assert(balls[0].active && balls[1].active && balls[2].active);
    balls[1].active=balls[2].active=0;
    activate(GUARD);
    balls[0].y=(FB_HEIGHT-1)*Q; balls[0].dy=28;
    advance(); assert(!guard && balls[0].active && balls[0].dy<0 && lives==3);
    activate(LIFE); assert(lives==4);
    activate(SLOW); ticks=0;
    balls[0]=(struct ball){80*Q,100*Q,8,-30,0,1};
    int old_y=balls[0].y; advance();
    assert(balls[0].y==old_y-30);
    drops[0]=(struct pickup){center_x(),PAD_Y-1,TURBO};
    advance(); assert(!drops[0].kind && turbo==EFFECT_TICKS);
}

static void test_bricks(void)
{
    stage=0; board();
    for(unsigned i=0;i<ROWS*COLS;++i) tiles[i]=EMPTY;
    tiles[0]=RED; tiles[1]=ARMOR; tiles[2]=STEEL; remaining=2;
    activate(PIERCE);
    for(unsigned j=0;j<4;++j) {
        unsigned col=j==3?2:j==2?1:j;
        int x=(13+19*(int)col)*Q,oy=(BRICK_TOP+8)*Q;
        struct ball b={x,oy-Q,0,-Q,0,1};
        int hit=strike(&b,x,oy,pierce!=0);
        assert(hit==(int)col);
        if(j==0) assert(b.dy<0); /* Piercing crosses a normal brick. */
        else assert(b.dy>0);    /* Both armor hits and steel deflect it. */
        damage(col);
        if(j==1) assert(tiles[1]==CRACKED && remaining==1);
    }
    assert(!tiles[0] && !tiles[1] && tiles[2]==STEEL && !remaining);
}

int main(void)
{
    test_layouts();
    test_powerups();
    test_bricks();
    new_game();
    assert(lives==5 && stage==0 && phase==READY);
    lives=0; score=12; phase=LOST; ok();
    assert(lives==5 && !score && phase==READY);
    lives=0; phase=WIN; ok();
    assert(lives==5 && phase==READY);
    for(unsigned run=1;run<=12;++run) {
        seed=0x12892311u*run;
        stage=0; lives=3; score=0; board();
        unsigned ticks;
        for(ticks=0;ticks<48000 && phase!=LOST && phase!=WIN;++ticks) {
            int input=auto_input(), old=pad, max=paddle_step();
            assert(input>=-1 && input<=1);
            steer(input);
            assert(abs_int(pad-old)<=max);
            advance();
        }
        if(phase!=WIN) {
            fprintf(stderr,"seed %u stopped at stage %u after %u ticks, lives %d\n",
                    run,stage+1,ticks,lives);
            return 1;
        }
    }
    puts("10 authored stages cleared on 12 seeds; shared steering, armor and all 7 power-ups OK");
}
