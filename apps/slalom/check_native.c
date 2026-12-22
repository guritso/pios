#define SLALOM_NATIVE_TEST
#include "slalom.c"
int main(int argc,char **argv)
{
    assert(argc==2);pkg_path=argv[1];
    assert(open_atlas("slalom"));
    uint32_t viewhash[COURSES]={0};
    for(int c=0;c<COURSES;c++) {
        assert(new_race(c));unsigned gates=0;
        for(int i=0;i<ROWS;i++)gates+=section(i)->gate;
        assert(!io_error);
        race.countdown=0;pilot=1;
        unsigned steps=0;
        while(!race.finished&&steps++<4500){
            advance();
            if((steps&63)==1){
                paint(race.pos,race.lane16/16,race.bank);assert(!io_error);
                for(unsigned y=0;y<FB_HEIGHT;y+=3)for(unsigned x=0;x<FB_WIDTH;x+=3)
                    viewhash[c]=viewhash[c]*16777619u^fbmem[y][x];
            }
        }
        assert(race.finished && (unsigned)(race.score+race.missed)==gates &&
               (unsigned)race.score*4>=gates*3 && race.pos==END);
        printf("%s: %d/%u gates; finish at %u ticks; RGB565 sample %08x\n",courses[c],race.score,gates,race.ticks,viewhash[c]);
        for(int i=0;i<c;i++)assert(viewhash[c]!=viewhash[i]);
    }
    assert(new_race(0));pilot=0;race.countdown=0;held=-1;held_key='4';
    for(int i=0;i<100;i++)advance();
    assert(race.lane16==-22*16);
    held=1;for(int i=0;i<100;i++)advance();
    assert(race.lane16==22*16 && race.missed>0);
    assert(!new_race(6));
    close(image_fd);
    return 0;
}
