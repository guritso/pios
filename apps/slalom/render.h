#pragma once
#include "inv.h"

#define RGB(r,g,b) ((uint16_t)((((r)>>3)<<11)|(((g)>>2)<<5)|((b)>>3)))
enum { FOCAL=91, HORIZON=49, VIEW=22 };
typedef struct { int x,y; } Point;
static uint16_t fbmem[FB_HEIGHT][FB_WIDTH] __attribute__((aligned(4)));
static int camx, camy, axis, look;
static int clampi(int x,int a,int b){return x<a?a:x>b?b:x;}
static int lerp16(int a,int b,int t){return a+((b-a)*t>>4);}

static void span(int y,int left,int right,uint16_t c)
{
    left=clampi(left,0,FB_WIDTH); right=clampi(right,0,FB_WIDTH);
    if(right<=left) return;
    uint16_t *p=fbmem[y]+left;
    unsigned n=(unsigned)(right-left);
    if(((uintptr_t)p&2u) && n){*p++=c; n--;}
    uint32_t pair=(uint32_t)c|((uint32_t)c<<16);
    typedef uint32_t unaliased __attribute__((may_alias));
    unaliased *q=(unaliased *)(void *)p;
    while(n>=8) {q[0]=pair;q[1]=pair;q[2]=pair;q[3]=pair;q+=4;n-=8;}
    while(n>=2){*q++=pair; n-=2;}
    if(n) *(uint16_t *)(void *)q=c;
}
static void box(int x,int y,int w,int h,uint16_t c)
{
    int b=clampi(y+h,0,FB_HEIGHT);
    for(y=clampi(y,0,FB_HEIGHT);y<b;y++) span(y,x,x+w,c);
}
/* Reciprocal slopes produce subpixel edges without software divides in the draw loop. */
static int slope(Point a,Point b)
{
    unsigned dy=(unsigned)(b.y-a.y);
    return dy && dy<2048 ? ((b.x-a.x)*(int)inv[dy]>>7):0;
}
static void bands(int y,int bottom,int ax,int bx,int ad,int bd,uint16_t c)
{
    if(y<0){ax-=ad*y;bx-=bd*y;y=0;}
    bottom=clampi(bottom,0,FB_HEIGHT);
    for(;y<bottom;y++,ax+=ad,bx+=bd) {
        int x=(ax+127)>>8, xx=(bx+127)>>8;
        if(x<xx) span(y,x,xx,c);
        else if(xx<x) span(y,xx,x,c);
    }
}
static void tri(Point a,Point b,Point c,uint16_t color,int cull)
{
    if((a.y<0&&b.y<0&&c.y<0)||(a.y>=FB_HEIGHT&&b.y>=FB_HEIGHT&&c.y>=FB_HEIGHT)||
       (a.x<0&&b.x<0&&c.x<0)||(a.x>=FB_WIDTH&&b.x>=FB_WIDTH&&c.x>=FB_WIDTH))return;
    int winding=(b.x-a.x)*(c.y-a.y)-(b.y-a.y)*(c.x-a.x);
    if(!winding || (cull && winding>0))return;
    Point t;
    if(a.y>b.y){t=a;a=b;b=t;} if(b.y>c.y){t=b;b=c;c=t;} if(a.y>b.y){t=a;a=b;b=t;}
    int d=slope(a,c),l=slope(a,b),r=slope(b,c);
    if(a.y<b.y) bands(a.y,b.y,a.x*256,a.x*256,l,d,color);
    if(b.y<c.y) bands(b.y,c.y,b.x*256,a.x*256+d*(b.y-a.y),r,d,color);
}
static void quad(Point a,Point b,Point c,Point d,uint16_t color,int cull)
{tri(a,b,c,color,cull);tri(a,c,d,color,cull);}
static Point project(int x,int y,int z)
{
    int scale=(int)inv[z]*FOCAL;
    return (Point){axis+((x-camx)*scale>>15),HORIZON-((y-camy)*scale>>15)};
}
static Point craft_point(int x,int y,int z,int lean,int xo)
{
    return (Point){80+xo+((x*FOCAL*(int)inv[z])>>15),
       HORIZON-(((y+(x*lean>>5))*FOCAL*(int)inv[z])>>15)};
}
static uint16_t half_light(uint16_t a,uint16_t b)
{return (uint16_t)(((a&0xf7deu)>>1)+((b&0xf7deu)>>1));}
static uint16_t shadow(uint16_t c){return half_light(c,RGB(18,22,43));}

static void draw_gate(const struct slice *s,int z,int flash)
{
    int x=s->center+s->gx,y=s->elevation,w=s->half,h=11;
    uint16_t edge=flash?0xffff:s->ink[13];
    for(int side=-1;side<=1;side+=2) {
        int a=x+side*w, b=a+side*2;
        Point A=project(a,y,z),B=project(b,y,z),C=project(b,y+h,z),D=project(a,y+h,z);
        Point E=project(b,y+h,z+2),F=project(b,y,z+2);
        quad(B,F,E,C,shadow(edge),0);
        quad(A,B,C,D,edge,0);
        quad(project(a,y+h-2,z),project(b,y+h-2,z),C,D,0xffff,0);
        /* Open central notch: visually distinguish a real scoring gate from rock. */
        quad(D,C,project(b-side*4,y+h+3,z),project(a-side*4,y+h+3,z),edge,0);
    }
}
static void draw_ship(int lean,int xo,int flash,int boost,int t)
{
    const int a=clampi(lean,-8,8);
#define PT(x,y,z) craft_point(x,y,z,a,xo)
    Point nose=PT(0,-11,42),mid=PT(0,-9,27),tail=PT(0,-11,18),
          l=PT(-8,-11,22),r=PT(8,-11,22),ll=PT(-6,-12,18),rr=PT(6,-12,18);
    Point shadowl=craft_point(-7,-14,25,0,xo),shadowr=craft_point(7,-14,25,0,xo);
    tri(shadowl,shadowr,craft_point(0,-14,39,0,xo),RGB(36,36,55),0);
    uint16_t left=flash?RGB(255,164,111):RGB(109,184,201);
    uint16_t right=flash?RGB(255,91,94):RGB(53,99,143);
    tri(nose,l,mid,left,0);tri(nose,mid,r,right,0);
    quad(l,ll,tail,mid,RGB(45,74,114),0);quad(mid,tail,rr,r,RGB(42,57,93),0);
    tri(nose,PT(-2,-10,29),mid,RGB(230,253,231),0);
    tri(nose,mid,PT(2,-10,29),RGB(124,244,221),0);
    tri(l,PT(-5,-11,24),ll,RGB(252,139,104),0);tri(r,rr,PT(5,-11,24),RGB(250,117,91),0);
    uint16_t flame=boost?RGB(255,169,85):RGB(71,221,252);
    for(int side=-1;side<=1;side+=2){
        tri(PT(side*4,-11,20),PT(side*2,-11,20),PT(side*3,-11,boost?14+(t&1):16+(t&1)),flame,0);
    }
#undef PT
}
#define G(a,b,c,d,e) (((a)<<12)|((b)<<9)|((c)<<6)|((d)<<3)|(e))
static const uint16_t letters[]={
 G(2,5,7,5,5),G(6,5,6,5,6),G(3,4,4,4,3),G(6,5,5,5,6),G(7,4,6,4,7),G(7,4,6,4,4),
 G(3,4,5,5,3),G(5,5,7,5,5),G(7,2,2,2,7),G(1,1,1,5,2),G(5,5,6,5,5),G(4,4,4,4,7),
 G(5,7,7,5,5),G(5,7,7,7,5),G(2,5,5,5,2),G(6,5,6,4,4),G(2,5,5,7,3),G(6,5,6,5,5),
 G(3,4,2,1,6),G(7,2,2,2,2),G(5,5,5,5,7),G(5,5,5,5,2),G(5,5,7,7,5),G(5,5,2,5,5),
 G(5,5,2,2,2),G(7,1,2,4,7)};
static const uint16_t digits[]={G(7,5,5,5,7),G(2,6,2,2,7),G(7,1,7,4,7),G(7,1,7,1,7),
 G(5,5,7,1,1),G(7,4,7,1,7),G(7,4,7,5,7),G(7,1,1,2,2),G(7,5,7,5,7),G(7,5,7,1,7)};
static void textat(int x,int y,const char *s,uint16_t col)
{
    for(;*s;s++,x+=4){
        int g=(*s>='A'&&*s<='Z')?letters[*s-'A']:(*s>='0'&&*s<='9')?digits[*s-'0']:
              *s==':'?G(0,2,0,2,0):*s=='/'?G(1,1,2,4,4):0;
        for(int j=0;j<5;j++)for(int i=0;i<3;i++)if(g&(1<<(14-j*3-i))) fbmem[y+j][x+i]=col;
    }
}

struct ring{Point p[NX];int x,y,z;uint16_t edge;};
static void make_ring(struct ring *r,int idx,int phase,int distance)
{
    const struct slice *a=section(idx),*b=phase?section(idx+1):a;
    r->x=lerp16(a->center,b->center,phase);
    r->y=lerp16(a->elevation,b->elevation,phase);r->z=distance;
    int factor=(int)inv[distance]*FOCAL;
    for(int j=0;j<NX;j++){
        r->p[j].x=axis+((r->x+offsets[j]-camx)*factor>>15);
        r->p[j].y=HORIZON-((lerp16(a->h[j],b->h[j],phase)-camy)*factor>>15);
    }
    r->edge=a->ink[13];
}
static void ground(int row,int phase)
{
    struct ring ring[2];unsigned n=0;
    make_ring(ring,row+VIEW,0,6+16*VIEW-phase);
    for(int j=VIEW-1;j>=0;j--){
        struct ring *far=&ring[n],*near=&ring[n^1];
        int k=row+j,z=j?6+16*j-phase:6;
        struct slice *s=section(k);
        make_ring(near,k,j?0:phase,z);
        for(int col=0;col<NX-1;col++) {
            uint16_t ink=s->ink[col];
            quad(near->p[col],near->p[col+1],far->p[col+1],far->p[col],ink,1);
        }
        if(j<17 && (k&3)<2) {
            for(int h=-1;h<=1;h+=2) {
                int line=h*13;
                Point a=project(near->x+line,near->y,near->z),b=project(far->x+line,far->y,far->z);
                quad(a,project(near->x+line+1,near->y,near->z),
                       project(far->x+line+1,far->y,far->z),b,s->ink[13],1);
            }
        }
        if(j && s->gate && k<ROWS)draw_gate(s,z,0);
        n^=1;
    }
}
static void landscape(int pos,int lane,int lean,int flash,int boost,unsigned tick)
{
    int row=pos>>4,phase=pos&15;
    const struct slice *a=section(row),*b=section(row+1),*ahead=section(row+7);
    int x=lerp16(a->center,b->center,phase), y=lerp16(a->elevation,b->elevation,phase);
    look=(ahead->center-x)*2;
    axis=80-clampi(look,-14,14);
    camx=x+lane*3/4; camy=y+14;
    unsigned scroll=(unsigned)(48+x/2+lane/3+look)&255u;
    for(int j=0;j<SKY_H;j++){
        const uint16_t *src=panorama[j];uint16_t *dst=fbmem[j];
        unsigned first=SKY_W-scroll;if(first>FB_WIDTH)first=FB_WIDTH;
        for(unsigned i=0;i<first;i++)dst[i]=src[scroll+i];
        for(unsigned i=first;i<FB_WIDTH;i++)dst[i]=src[i-first];
    }
    for(int j=SKY_H;j<FB_HEIGHT;j++)span(j,0,FB_WIDTH,a->ink[6]);
    ground(row,phase);
    draw_ship(lean,lane/2,flash,boost,(int)tick);
}
