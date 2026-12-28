#pragma once
#include "pios/battery.h"

static inline int estimated_percent(int mv)
{
    /* Approximate unloaded single-cell curve from the supplied guide.
       This is an explicitly labeled estimate, not a calibrated fuel gauge. */
    static const short curve[][2] = {
        {3200,0}, {3500,5}, {3700,20}, {3800,40}, {3900,60},
        {4050,80}, {4180,95}, {4200,100}
    };
    if (mv <= curve[0][0]) return 0;
    for (unsigned i=1; i<sizeof curve/sizeof *curve; ++i)
        if (mv <= curve[i][0]) {
            int d = curve[i][0]-curve[i-1][0];
            return curve[i-1][1] +
                ((mv-curve[i-1][0])*(curve[i][1]-curve[i-1][1])+d/2)/d;
        }
    return 100;
}

struct gauge {
    struct battery_info info;
    unsigned low, high, sum, samples, automatic, plugged, warning;
    uint32_t last, history_ms;
};

static inline void gauge_reference(struct gauge *g, unsigned mv)
{
    *g=(struct gauge){.info={.full_mv=mv ? mv : 4200,.custom=!!mv,.minutes=-1}};
}

static inline unsigned gauge_parse(const char *buf, int len)
{
    if (len!=5 || buf[4]!='\n') return 0;
    unsigned mv=0;
    for (int i=0;i<4;i++) {
        if (buf[i]<'0' || buf[i]>'9') return 0;
        mv=mv*10+buf[i]-'0';
    }
    return mv>=4000 && mv<=4200 ? mv : 0;
}

static inline int gauge_percent(const struct gauge *g, int mv)
{
    if (mv>= (int)g->info.full_mv) return 100;
    if (mv>3900)
        mv=3900+(mv-3900)*300/((int)g->info.full_mv-3900);
    return estimated_percent(mv);
}

static inline void gauge_start(struct gauge *g, unsigned automatic)
{
    g->automatic=automatic;
    g->samples=g->sum=g->high=0;
    g->low=4200;
    g->info.state=BAT_SAMPLING;
    g->info.remaining=60;
}

static inline void gauge_history(struct gauge *g, unsigned mv, uint32_t now)
{
    struct battery_info *b=&g->info;
    if (b->count && now-g->history_ms<60000) return;
    g->history_ms=now;
    if (b->count==16) {
        for (int i=1;i<16;i++) b->history[i-1]=b->history[i];
        b->count--;
    }
    b->history[b->count++]=mv;
    b->minutes=-1;
    if (b->count<6) return;
    for (unsigned i=1;i<b->count;i++)
        if (b->history[i]>b->history[i-1]) return;
    int pct=gauge_percent(g,mv), drop=gauge_percent(g,b->history[0])-pct;
    if (drop>=2) b->minutes=pct*(int)(b->count-1)/drop;
}

/* Called every five seconds. Return a candidate for durable storage. */
static inline unsigned gauge_feed(struct gauge *g, uint32_t now, int valid, int external, unsigned mv)
{
    struct battery_info *b=&g->info;
    int gap=now-g->last>6500;
    g->last=now;
    if (!valid || gap) {
        b->count=0;
        b->minutes=-1;
    }
    if (valid) gauge_history(g,mv,now);
    if (g->plugged && valid && !gap && b->custom && mv>=b->full_mv+10 &&
        b->state!=BAT_SAMPLING) gauge_start(g,1);
    g->plugged=external==1;
    if (b->state!=BAT_SAMPLING) return 0;
    if (!valid) b->state=BAT_UNPLUG;
    else if (mv<4000 || mv>4200) b->state=BAT_RANGE;
    else if (gap && g->samples) b->state=BAT_UNSTABLE;
    else {
        if (mv<g->low) g->low=mv;
        if (mv>g->high) g->high=mv;
        g->sum+=mv;
        g->samples++;
        if (g->high-g->low>20) b->state=BAT_UNSTABLE;
        else if (g->samples<13) {
            b->remaining=65-5*g->samples;
            return 0;
        } else {
            unsigned mean=(g->sum+6)/13;
            if (!g->automatic || mean>=b->full_mv+10) return mean;
        }
    }
    b->remaining=0;
    if (g->automatic) b->state=BAT_IDLE;
    return 0;
}
