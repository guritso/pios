#pragma once
#include <stdint.h>

enum { COURSES=6, ROWS=832, NX=14, SKY_W=256, SKY_H=64, SKY_B=SKY_W*SKY_H*2, GROUP=16 };
struct slice {
    int16_t center, elevation, gx;
    uint8_t half, gate;
    int16_t h[NX];
    uint16_t ink[NX];
};
enum { BLOCK=SKY_B + ROWS * sizeof(struct slice) };
struct footer {
    char magic[4]; uint16_t version, courses; uint32_t rows, block, base, sky;
};
_Static_assert(sizeof(struct slice)==64 && sizeof(struct footer)==24,"on-disk layout");
static const char *const courses[COURSES]={"SOLSTICE","AZURE","EMBER","CIRRUS","ORBIT","VERDANT"};
static const int16_t offsets[NX]={-208,-124,-82,-55,-36,-23,-14,14,23,36,55,82,124,208};
static uint16_t panorama[SKY_H][SKY_W];
static struct cache_group { int first; struct slice s[GROUP]; } cache[4];
static struct footer foot;
static int image_fd, course, course_base, io_error;

static int read_at(int pos,void *buf,unsigned len)
{
    if(sys_lseek(image_fd,pos,SEEK_SET_)!=pos) return 0;
    unsigned char *p=buf;
    while(len) {
        unsigned n=len>2048 ? 2048 : len;
        int k=sys_read(image_fd,p,n);
        if(k<=0 || (unsigned)k>n) return 0;
        len-=(unsigned)k; p+=k;
    }
    return 1;
}

static int open_atlas(const char *self)
{
    /* Installed names resolve to the same verified image as the loader.
     * A directly launched development ELF may instead supply an absolute argv[0]. */
    if(self && self[0]=='/') image_fd=sys_open(self,O_RDONLY);
    else image_fd=-1;
    if(image_fd<0) image_fd=sys_open("/bin/slalom",O_RDONLY);
    if(image_fd<0) return 0;
    int end=sys_lseek(image_fd,0,SEEK_END_);
    if(end<(int)sizeof foot || !read_at(end-(int)sizeof foot,&foot,sizeof foot)) return 0;
    return foot.magic[0]=='S' && foot.magic[1]=='L' && foot.magic[2]=='M' && foot.magic[3]=='3' &&
        foot.version==1 && foot.courses==COURSES && foot.rows==ROWS && foot.block==BLOCK &&
        foot.sky==SKY_B && end>=COURSES*BLOCK+(int)sizeof foot+52 &&
        foot.base==(unsigned)end-COURSES*BLOCK-sizeof foot;
}

static int load_course(int c)
{
    if(c<0 || c>=COURSES) return 0;
    course=c; course_base=(int)foot.base+c*BLOCK;
    for(int i=0;i<4;i++) cache[i].first=-1;
    io_error=0;
    return read_at(course_base,panorama,sizeof panorama);
}

static struct slice *section(int index)
{
    if(index<0) index=0;
    if(index>=ROWS) index=ROWS-1;
    int base=index&~(GROUP-1);
    struct cache_group *g=&cache[(index/GROUP)&3];
    if(g->first!=base && !io_error) {
        if(!read_at(course_base+SKY_B+base*(int)sizeof(struct slice),g->s,sizeof g->s))
            io_error=1;
        else {
            /* Bounds also keep fixed-point arithmetic safe on a malformed dev file. */
            for(unsigned k=0;k<GROUP;k++) {
                struct slice *s=g->s+k;
                if(s->center < -128 || s->center>128 || s->elevation < -32 || s->elevation>32 ||
                    s->gx < -14 || s->gx>14 || !s->half || s->half>14 || s->gate>1) io_error=1;
                for(int j=0;j<NX;j++) if(s->h[j] < -36 || s->h[j]>110) io_error=1;
            }
            g->first=base;
        }
    }
    static struct slice safe; /* first failed read exits before presenting this frame. */
    return io_error?&safe:&g->s[index-base];
}
