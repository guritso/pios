#include "render.h"
#include "sdk/input.h"
#include "sdk/layout.h"

/* Torus benchmark: Q8 rotation and bounded integer perspective, outward
 * winding, flat diffuse light and a far-to-near depth bucket painter.
 * No shared framebuffer pointer, charger/other MMIO, threads or imports. */
enum { RINGS = 24, TUBE_NORMAL = 8, TUBE_HEAVY = 12, Z_BUCKETS = 128,
       VERTICES = RINGS*TUBE_HEAVY, TRIANGLES = 2*VERTICES, HUD_HEIGHT = 18 };
#ifdef TORUS_FAST_BUILD
enum { FPS_CAPACITY = 512 };
#else
enum { FPS_CAPACITY = 128 };
#endif
#ifndef TORUS_FAST_BUILD
static const int16_t q24[] = {
       0,  66, 128, 181, 222, 247, 256, 247, 222, 181, 128,  66,
       0, -66,-128,-181,-222,-247,-256,-247,-222,-181,-128, -66
};
#else
/* Q12 table includes the model-space midpoints of both tessellations. */
static const int16_t model_sin[48] = {
        0,  535, 1060, 1567, 2048, 2493, 2896, 3250,
     3547, 3784, 3956, 4061, 4096, 4061, 3956, 3784,
     3547, 3250, 2896, 2493, 2048, 1567, 1060,  535,
        0, -535,-1060,-1567,-2048,-2493,-2896,-3250,
    -3547,-3784,-3956,-4061,-4096,-4061,-3956,-3784,
    -3547,-3250,-2896,-2493,-2048,-1567,-1060, -535,
};
enum { MODEL_ONE = 256, TRIG_ONE = 4096, SUBPIXEL = 16 };
#endif
static const int16_t q64[] = {
       0,  25,  50,  74,  98, 121, 142, 162,
     181, 198, 213, 226, 237, 245, 251, 255,
     256, 255, 251, 245, 237, 226, 213, 198,
     181, 162, 142, 121,  98,  74,  50,  25,
       0, -25, -50, -74, -98,-121,-142,-162,
    -181,-198,-213,-226,-237,-245,-251,-255,
    -256,-255,-251,-245,-237,-226,-213,-198,
    -181,-162,-142,-121, -98, -74, -50, -25
};

struct vtx { int16_t x, y, z, u, v; };
struct face { uint16_t a, b, c, rgb; int16_t next; };
static struct {
    struct vtx vertex[VERTICES];
    struct face face[TRIANGLES];
    int16_t depth[Z_BUCKETS];
    uint8_t heavy, held;
#ifdef TORUS_FAST_BUILD
    uint8_t throttled, pace_held;
#endif
} scratch __attribute__((section(".module_state"))) = {0};

static struct {
    uint32_t frames[FPS_CAPACITY], started, newest_eviction;
    unsigned head, count;
    uint8_t begun, ready, overflow;
} fps __attribute__((section(".module_state"))) = {0};

static unsigned callbacks(uint32_t now)
{
    if (!fps.begun) {
        fps.begun = 1;
        fps.started = now;
    }
    if (now - fps.started >= 1000)
        fps.ready = 1;
    while (fps.count && now - fps.frames[fps.head] >= 1000) {
        fps.head = (fps.head+1)&(FPS_CAPACITY-1);
        --fps.count;
    }
    if (fps.count == FPS_CAPACITY) {
        fps.newest_eviction = fps.frames[fps.head];
        fps.overflow = 1;
        fps.head = (fps.head+1)&(FPS_CAPACITY-1);
        --fps.count;
    }
    fps.frames[(fps.head+fps.count)&(FPS_CAPACITY-1)] = now;
    ++fps.count;
    if (fps.overflow && now - fps.newest_eviction >= 1000)
        fps.overflow = 0;
    return !fps.ready ? 0 : fps.overflow ? FPS_CAPACITY+1 : fps.count;
}

static int abs_loom(int v) { return v < 0 ? -v : v; }
static int maximum(int a, int b) { return a > b ? a : b; }
static int minimum(int a, int b) { return a < b ? a : b; }

/* Only positive, known-bounded magnitudes enter this divide. It never uses
 * an ARM runtime helper. Its final argument is the highest quotient bit. */
static unsigned quotient(unsigned numerator, unsigned denominator, unsigned bit)
{
    unsigned q = 0;
    for (; bit; bit >>= 1) {
        unsigned part = denominator*bit;
        if (numerator >= part) {
            numerator -= part;
            q |= bit;
        }
    }
    return q;
}

#ifndef TORUS_FAST_BUILD
static int perspective(int axis, int z, unsigned focal)
{
    unsigned q = quotient((unsigned)abs_loom(axis)*focal, (unsigned)(167-z), 64);
    return axis < 0 ? -(int)q : (int)q;
}

static void vertices(unsigned w, unsigned h, uint32_t now, unsigned tube, unsigned focal)
{
    unsigned yaw = (now>>6)+6, pitch = (now>>7)+9;
    int cy = q64[(yaw+16)&63], sy = q64[yaw&63];
    int cx = q64[(pitch+16)&63], sx = q64[pitch&63];
    unsigned phi_step = tube == TUBE_NORMAL ? 3 : 2;
    unsigned p = 0;
    for (unsigned i = 0; i < RINGS; ++i) {
        int co = q24[(i+6)%24], si = q24[i];
        for (unsigned j = 0, phi = 0; j < tube; ++j, phi += phi_step) {
            int radius = 43+(14*q24[(phi+6)%24])/256;
            int x = (radius*co)/256, y = (radius*si)/256;
            int z = (14*q24[phi])/256;
            int a = (x*cy + z*sy)/256, b = (z*cy - x*sy)/256;
            int c = (y*cx - b*sx)/256, d = (y*sx + b*cx)/256;
            scratch.vertex[p++] = (struct vtx){
                .x=a, .y=c, .z=d,
                .u=(int)(w/2)+perspective(a,d,focal),
                .v=(int)(h/2)-perspective(c,d,focal),
            };
        }
    }
}

#else
struct axis3 { int x, y, z; };
struct pose { int cy, sy, cx, sx; };

static int interpolated(uint32_t now, unsigned shift, unsigned offset)
{
    unsigned index = ((now>>shift)+offset)&63;
    int delta = q64[(index+1)&63]-q64[index];
    int part = 16*delta*(int)(now & ((1u<<shift)-1));
    int step = (int)((unsigned)abs_loom(part)>>shift);
    return 16*q64[index]+(part < 0 ? -step : step);
}

static struct pose pose_at(uint32_t now)
{
    /* Same full periods and phases (4096/8192 ms), Q12 sine/cosine. */
    return (struct pose){interpolated(now,6,6+16), interpolated(now,6,6),
                         interpolated(now,7,9+16), interpolated(now,7,9)};
}

/* Preserve fractions between yaw, pitch, projection and shading. Input
 * points are Q8 and independent normals are unit vectors in Q12. */
static struct axis3 rotate(struct pose p, struct axis3 v)
{
    int u = (v.x*p.cy+v.z*p.sy)/TRIG_ONE;
    int b = (v.z*p.cy-v.x*p.sy)/TRIG_ONE;
    return (struct axis3){u,(v.y*p.cx-b*p.sx)/TRIG_ONE,(v.y*p.sx+b*p.cx)/TRIG_ONE};
}

static int perspective(int axis, int z, unsigned focal)
{
    unsigned q = quotient((unsigned)abs_loom(axis)*focal*SUBPIXEL,
                          (unsigned)(167*MODEL_ONE-z), 1024);
    return axis < 0 ? -(int)q : (int)q;
}

static void vertices(unsigned w, unsigned h, struct pose pose, unsigned tube, unsigned focal)
{
    unsigned step = tube == TUBE_NORMAL ? 6 : 4;
    unsigned p = 0;
    for (unsigned i = 0; i < RINGS; ++i) {
        int co = model_sin[(2*i+12)%48], si = model_sin[2*i];
        for (unsigned j = 0, phi = 0; j < tube; ++j, phi += step) {
            int radius = 43*MODEL_ONE+14*model_sin[(phi+12)%48]/16;
            struct axis3 v = rotate(pose, (struct axis3){
                (radius*co)/TRIG_ONE,(radius*si)/TRIG_ONE,14*model_sin[phi]/16
            });
            scratch.vertex[p++] = (struct vtx){
                .x=v.x, .y=v.y, .z=v.z,
                .u=(int)(w/2)*SUBPIXEL+perspective(v.x,v.z,focal),
                .v=(int)(h/2)*SUBPIXEL-perspective(v.y,v.z,focal),
            };
        }
    }
}

static unsigned model_light(struct pose pose, unsigned theta, unsigned phi, int band)
{
    /* One model-space midpoint normal for the planar quad's two triangles.
     * It never depends on snapped screen points or rounded camera vertices. */
    int radial = model_sin[(phi+12)%48];
    struct axis3 n = rotate(pose, (struct axis3){
        radial*model_sin[(theta+12)%48]/TRIG_ONE,
        radial*model_sin[theta]/TRIG_ONE, model_sin[phi]
    });
    int dot = maximum(0,3*n.z-n.x+2*n.y);
    unsigned light = 6*TRIG_ONE + (unsigned)dot*6;
    /* Quantize each final channel, not the intermediate light intensity. */
    unsigned r = (((band ? 31u : 8u)*light)+(1u<<16))>>17;
    unsigned g = (((band ? 32u : 58u)*light)+(1u<<16))>>17;
    unsigned b5 = (((band ? 7u : 31u)*light)+(1u<<16))>>17;
    return r<<11 | g<<5 | b5;
}
#endif

#ifndef TORUS_FAST_BUILD
static unsigned flat_light(struct vtx a, struct vtx b, struct vtx c, int band)
{
    int x = b.x-a.x, y = b.y-a.y, z = b.z-a.z;
    int u = c.x-a.x, v = c.y-a.y, w = c.z-a.z;
    int nx = y*w-z*v, ny = z*u-x*w, nz = x*v-y*u;
    int norm = abs_loom(nx)+abs_loom(ny)+abs_loom(nz);
    int dot = 3*nz-nx+2*ny;
    unsigned l = 6;
    if (norm > 0 && dot > 0)
        l += quotient((unsigned)dot*8, (unsigned)norm, 16);
    unsigned r = ((band ? 31u : 8u)*l)>>5;
    unsigned g = ((band ? 32u : 58u)*l)>>5;
    unsigned b5 = ((band ? 7u : 31u)*l)>>5;
    return r<<11 | g<<5 | b5;
}
#endif

static unsigned queue_face(unsigned i, unsigned a, unsigned b, unsigned c, int paint)
{
    struct vtx pa = scratch.vertex[a], pb = scratch.vertex[b], pc = scratch.vertex[c];
    int area = (pb.u-pa.u)*(pc.v-pa.v)-(pb.v-pa.v)*(pc.u-pa.u);
    if (area >= 0) return i;  /* Logical screen has y downward. */
#ifdef TORUS_FAST_BUILD
    int depth = ((int)pa.z+pb.z+pc.z+224*MODEL_ONE)/(4*MODEL_ONE);
#else
    int depth = ((int)pa.z+pb.z+pc.z+224)/4;
#endif
    unsigned bucket = (unsigned)minimum(Z_BUCKETS-1, maximum(0,depth));
#ifdef TORUS_FAST_BUILD
    scratch.face[i] = (struct face){a,c,b,(uint16_t)paint,scratch.depth[bucket]};
#else
    scratch.face[i] = (struct face){a,c,b,flat_light(pa,pb,pc,paint),scratch.depth[bucket]};
#endif
    scratch.depth[bucket] = (int16_t)i;
    return i+1;
}

struct edge {
    int u_step, v_step, first;
};
static struct edge make_edge(struct vtx a, struct vtx b, int x, int y)
{
    int dx = b.u-a.u, dy = b.v-a.v;
    int bias = dy < 0 || (!dy && dx > 0) ? 0 : -1;
#ifdef TORUS_FAST_BUILD
    int cx = SUBPIXEL*x+SUBPIXEL/2, cy = SUBPIXEL*y+SUBPIXEL/2;
    return (struct edge){-SUBPIXEL*dy,SUBPIXEL*dx,dx*(cy-a.v)-dy*(cx-a.u)+bias};
#else
    return (struct edge){-2*dy, 2*dx, dx*(2*y+1-2*a.v)-dy*(2*x+1-2*a.u)+bias};
#endif
}

struct budget { unsigned tested, paint, tests_left, pixels_left; };
static int paint_face(const struct screen_v2 *s, struct face f, struct budget *budget)
{
    struct vtx a = scratch.vertex[f.a], b = scratch.vertex[f.b], c = scratch.vertex[f.c];
#ifdef TORUS_FAST_BUILD
    int lo_x = maximum(0,minimum(a.u,minimum(b.u,c.u))/SUBPIXEL);
    int hi_x = minimum((int)s->text.width-1,maximum(a.u,maximum(b.u,c.u))/SUBPIXEL);
    int lo_y = maximum(HUD_HEIGHT,minimum(a.v,minimum(b.v,c.v))/SUBPIXEL);
    int hi_y = minimum((int)s->height-HUD_HEIGHT,maximum(a.v,maximum(b.v,c.v))/SUBPIXEL);
#else
    int lo_x = maximum(0,minimum(a.u,minimum(b.u,c.u)));
    int hi_x = minimum((int)s->text.width-1,maximum(a.u,maximum(b.u,c.u)));
    int lo_y = maximum(HUD_HEIGHT,minimum(a.v,minimum(b.v,c.v)));
    int hi_y = minimum((int)s->height-HUD_HEIGHT,maximum(a.v,maximum(b.v,c.v)));
#endif
    if (lo_x > hi_x || lo_y > hi_y)
        return 1;
    struct edge e0 = make_edge(a,b,lo_x,lo_y), e1 = make_edge(b,c,lo_x,lo_y);
    struct edge e2 = make_edge(c,a,lo_x,lo_y);
    for (int y = lo_y; y <= hi_y; ++y,
         e0.first += e0.v_step, e1.first += e1.v_step, e2.first += e2.v_step) {
        int w0 = e0.first, w1 = e1.first, w2 = e2.first;
        for (int x = lo_x; x <= hi_x; ++x, w0 += e0.u_step, w1 += e1.u_step, w2 += e2.u_step) {
            if (!budget->tests_left) return 0;
            --budget->tests_left;
            ++budget->tested;
            if (w0 >= 0 && w1 >= 0 && w2 >= 0) {
                if (!budget->pixels_left) return 0;
                --budget->pixels_left;
                ++budget->paint;
                s->pixel(x,y,f.rgb);
            }
        }
    }
    return 1;
}

static char *number(char *out, unsigned n)
{
    if (n >= 100) {
        *out++ = '0' + n/100;
        n %= 100;
        *out++ = '0' + n/10;
    } else if (n >= 10) {
        *out++ = '0' + n/10;
    }
    *out++ = '0' + n%10;
    return out;
}

static void hud(const struct screen_v2 *s, unsigned tris, unsigned drawn, int stopped, int lcd_fps)
{
    char title[16] = "TORO ";
    char *p = number(title+5,tris);
    *p++ = '/';
    p = number(p,drawn);
    *p++ = 'T';
    if (stopped) *p++ = '!';
    *p = 0;
    s->text.line(2,title,0x47fa);

    int draws = lcd_fps == TORUS_DRAW_RATE;
    unsigned rate = draws ? callbacks(s->frame_ms) : (unsigned)lcd_fps;
#ifdef TORUS_PACKAGE
    const char *label = draws ? "DRAW " : "LCD ";
#else
    const char *label = "FPS ";
#endif
    char footer[16];
    p = footer;
    while (*label) *p++ = *label++;
    if ((draws && !rate) || lcd_fps == TORUS_LCD_WARMUP) {
        *p++ = '-';
        *p++ = '-';
    } else if (draws && rate > FPS_CAPACITY) {
        *p++ = '>';
        p = number(p,FPS_CAPACITY);
    } else {
        p = number(p,rate);
    }
#ifdef TORUS_FAST_BUILD
    *p++ = scratch.throttled ? 'N' : 'F';
#endif
    if (s->text.width > WIDTH) {
        *p++ = ' '; *p++ = '2'; *p++ = scratch.heavy ? '-' : '+';
    }
    *p = 0;
    int y=(int)s->height-17;
    s->text.line(y,footer,0x94f3);
    s->text.line(y,s->text.width==WIDTH ? "         Voltar" : "             Voltar",0x94f3);
}

__attribute__((section(".entry")))
#ifdef TORUS_PACKAGE
int draw(const struct screen_v2 *s, int lcd_fps)
#else
int draw(const struct screen_v2 *s)
#endif
{
#ifndef TORUS_PACKAGE
    int lcd_fps = TORUS_DRAW_RATE;
#endif
    unsigned w = s->text.width, h = s->height;
    if (!s->pixel || !((w == WIDTH && h == HEIGHT) || (w == HEIGHT && h == WIDTH)))
        return -1;

#ifdef TORUS_FAST_BUILD
    int key = screen_key(&s->text);
    int pace_pressed = key == '3';
    if (pace_pressed && !scratch.pace_held) scratch.throttled = !scratch.throttled;
    scratch.pace_held = pace_pressed;
    int pressed = key == '2';
#else
    int pressed = screen_key(&s->text) == '2';
#endif
    if (pressed && !scratch.held) scratch.heavy = !scratch.heavy;
    scratch.held = pressed;
    unsigned tube = scratch.heavy ? TUBE_HEAVY : TUBE_NORMAL;
#ifdef TORUS_FAST_BUILD
    struct pose pose = pose_at(s->frame_ms);
    unsigned phi_step = tube == TUBE_NORMAL ? 6 : 4;
    vertices(w,h,pose,tube,scratch.heavy ? 148 : 123);
#else
    vertices(w,h,s->frame_ms,tube,scratch.heavy ? 148 : 123);
#endif
    for (unsigned i = 0; i < Z_BUCKETS; ++i)
        scratch.depth[i] = -1;
    unsigned count = 0, attempted = 0;
    for (unsigned i = 0; i < RINGS; ++i) {
        unsigned next = (i+1)%RINGS, base = i*tube, second = next*tube;
        int band = (i/4)%2;
        for (unsigned j = 0; j < tube; ++j) {
            unsigned k = j+1 == tube ? 0 : j+1;
#ifdef TORUS_FAST_BUILD
            int paint = (int)model_light(pose,2*i+1,j*phi_step+phi_step/2,band);
#else
            int paint = band;
#endif
            count = queue_face(count,base+j,second+j,second+k,paint);
            count = queue_face(count,base+j,second+k,base+k,paint);
            attempted += 2;
        }
    }

    struct budget limit = {.tests_left = scratch.heavy ? 56000 : 36000,
                           .pixels_left = scratch.heavy ? 16000 : 10500};
    unsigned drawn = 0;
    int stopped = 0;
    /* Backfaces removed above; buckets approximate ordering by mean depth.
     * A triangle overlapping another at an equal depth can still have painter
     * artifacts. No whole-screen depth buffer, no work carried to next draw. */
    for (unsigned i = 0; i < Z_BUCKETS && !stopped; ++i)
        for (int j = scratch.depth[i]; j >= 0; j = scratch.face[j].next) {
            unsigned before = limit.paint;
            stopped = !paint_face(s,scratch.face[j],&limit);
            if (before != limit.paint) ++drawn;
            if (stopped) break;
        }
    hud(s,attempted,drawn,stopped,lcd_fps);
#ifdef TORUS_FAST_BUILD
    return scratch.throttled ? VUI2_ANIMATE : VUI2_ANIMATE_FAST;
#else
    return VUI2_ANIMATE;
#endif
}
