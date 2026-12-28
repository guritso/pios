#include <assert.h>
#include "drivers/power/gauge.h"

int main(void)
{
    struct gauge g;
    gauge_reference(&g,0);
    assert(gauge_parse("4120\n",5)==4120);
    assert(!gauge_parse("3999\n",5) && !gauge_parse("4201\n",5));
    assert(!gauge_parse("41.0\n",5) && !gauge_parse("4120",4));
    assert(gauge_percent(&g,4120)==88);
    gauge_start(&g,0);
    for (unsigned i=0;i<12;i++)
        assert(!gauge_feed(&g,i*5000,1,0,4120));
    assert(g.info.remaining==5);
    assert(gauge_feed(&g,60000,1,0,4120)==4120);
    assert(g.info.full_mv==4200); /* Not committed yet. */
    gauge_reference(&g,4120);
    assert(gauge_percent(&g,4120)==100);
    for (int i=2700;i<=4300;i++) {
        if(i<=3900) assert(gauge_percent(&g,i)==estimated_percent(i));
        assert(gauge_percent(&g,i)>=gauge_percent(&g,i-1));
    }
    gauge_start(&g,0);
    gauge_feed(&g,0,1,0,4100);
    gauge_feed(&g,5000,1,0,4121);
    assert(g.info.state==BAT_UNSTABLE);
    gauge_start(&g,0);
    gauge_feed(&g,10000,1,0,3999);
    assert(g.info.state==BAT_RANGE);
    gauge_start(&g,0);
    gauge_feed(&g,15000,0,1,4200);
    assert(g.info.state==BAT_UNPLUG && !g.info.count);
    gauge_feed(&g,20000,1,0,4060);
    assert(g.info.state!=BAT_SAMPLING);
    gauge_feed(&g,25000,0,1,4200);
    for (unsigned i=0;i<12;i++) assert(!gauge_feed(&g,30000+i*5000,1,0,4140));
    assert(gauge_feed(&g,90000,1,0,4140)==4140);
    gauge_reference(&g,0);
    for(unsigned i=0;i<=180;i++) gauge_feed(&g,i*5000,1,0,3900-i);
    assert(g.info.count==16 && g.info.minutes>0);
    gauge_feed(&g,905000,0,0,0);
    assert(g.info.minutes==-1 && !g.info.count);
}
