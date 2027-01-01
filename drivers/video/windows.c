/* One display session per physical seat. Only RGB565 storage, input transport and
 * process capabilities live here; window placement, decorations and key policy do not. */
#include "pios/memory.h"
#include <stdlib.h>
#include <string.h>
#include "pios.h"
#include "pios/layout.h"
#define PIOS_DISPLAY_DRIVER
#include "pios/display.h"
#define PIOS_INPUT_DRIVER
#include "pios/input.h"
#include "drivers/video/windows.h"
#include "drivers/video/geometry.h"

enum { NPAGES = (FB_BYTES+PAGE_SIZE-1)/PAGE_SIZE, NKEYS=32 };
struct window {
    struct window *next;
    int pid;
    unsigned geometry, frame_geometry, revision, first, end; /* dirty half-open row interval */
    unsigned char video, input, tick, reset, head, count, routes, immediate, keep_awake;
    struct input_event keys[NKEYS];
    uintptr_t pages[NPAGES];
    uint32_t rows[FB_ROW_WORDS];
};
static struct window *windows;
int wm_owner;
static int focused,activation;
static int direct_pid;
static unsigned pending, text_generation;

static struct window *findwin(int pid)
{
    for(struct window *w=windows;w;w=w->next) if(w->pid==pid) return w;
    return NULL;
}

static void full_damage(struct window *w)
{
    w->first=0; w->end=DISPLAY_GEOMETRY_HEIGHT(w->frame_geometry);
    memset(w->rows,0xff,sizeof w->rows);
}

static void ack_damage(struct window *w)
{
    w->first=w->end=0;
    memset(w->rows,0,sizeof w->rows);
    proc_fb_wake(w->pid);
}

static void notify(unsigned bits);

void wm_direct_cancel(void)
{
    struct window *w=findwin(direct_pid);
    direct_pid=0;
    if(w && w->video) {
        full_damage(w); /* COPY consumers need a complete new base. */
        notify(WM_DAMAGE);
    }
}

static void notify(unsigned bits)
{
    pending |= bits;
    proc_wm_wake(wm_owner);
}

int wm_acquire(struct proc *p)
{
    if(wm_owner) return -EBUSY_;
    if(!tty_vt_number(p->tty) || fb_owner!=p->pid || input_owner!=p->pid) return -EACCES_;
    wm_owner=p->pid; focused=0; pending=WM_CHANGE; ++text_generation;
    return 0;
}

/* A caller cannot join by setting DISPLAY, changing its cwd, or opening a tty.
 * An actual spawn/PTY ancestry is required (pids increase on creation). */
int wm_descendant(const struct proc *p)
{
    if(!wm_owner || p->pid==wm_owner) return 0;
    while(p->ppid>0 && p->ppid<p->pid) {
        if(p->ppid==wm_owner) return 1;
        p=proc_by_pid(p->ppid);
        if(!p) break;
    }
    return 0;
}

static void free_pages(struct window *w)
{
    for(unsigned i=0;i<NPAGES;i++) if(w->pages[i]) {
        page_free(w->pages[i]); w->pages[i]=0;
    }
}

static void drop(struct window *w)
{
    struct window **next=&windows;
    while(*next && *next!=w) next=&(*next)->next;
    if(*next) *next=w->next;
    free_pages(w); free(w);
}

int wm_open_client(struct proc *p,unsigned type)
{
    struct proc *server=proc_by_pid(wm_owner);
    if(!server || !wm_descendant(p) || server->pgid==p->pgid) return -EACCES_;
    struct window *w=findwin(p->pid);
    if(!w) {
        w=kcalloc(MEM_DISPLAY, 1,sizeof *w);
        if(!w) return -ENOMEM_;
        w->pid=p->pid; w->next=windows; windows=w;
    }
    if(type==FD_WFB) {
        if(w->video) return -EBUSY_;
        for(unsigned i=0;i<NPAGES;i++){
            w->pages[i]=page_alloc_for(MEM_DISPLAY);
            if(!w->pages[i]) {
                free_pages(w);
                if(!w->input) drop(w);
                return -ENOMEM_;
            }
        }
        w->geometry=w->frame_geometry=DISPLAY_LEGACY_GEOMETRY; w->video=1; w->immediate=w->keep_awake=0; full_damage(w); w->revision++;
        if(tty_foreground_child(p,focused))activation=p->pid;
        notify(WM_CHANGE|WM_DAMAGE);
    } else if(type==FD_WINPUT) {
        if(w->input) return -EBUSY_;
        w->input=1; w->head=w->count=w->tick=w->reset=w->routes=0;
    } else return -EINVAL_;
    return 0;
}

void wm_close_client(int pid,unsigned type)
{
    struct window *w=findwin(pid);
    if(!w) return;
    if(type==FD_WFB && w->video) {
        if(activation==pid||focused==pid)activation=0;
        if(direct_pid==pid) direct_pid=0;
        free_pages(w); w->video=0; w->immediate=w->keep_awake=0;
        if(focused==pid) {focused=0; ++text_generation;}
        notify(WM_CHANGE);
    } else if(type==FD_WINPUT) {
        if(focused==pid) ++text_generation;
        w->input=0; w->head=w->count=w->tick=w->reset=w->routes=0;
    }
    if(!w->video && !w->input) drop(w);
}

void wm_release(int pid)
{
    if(!wm_owner || wm_owner!=pid) return;
    wm_owner=focused=activation=direct_pid=pending=0; ++text_generation;
    /* Tombstone every outstanding session FD before freeing pages. Neither an
     * old descriptor nor an inherited one may affect a replacement session. */
    proc_wm_revoke();
    while(windows) {
        struct window *w=windows;
        struct proc *p=proc_by_pid(w->pid);
        if(p) { p->disowned=1; proc_signal_group_member(p->pid,SIGHUP); }
        drop(w);
    }
    proc_wake_blocked();
}

/* Aligned rows are compared a word at a time on ARM9. Syscall buffers
 * need not be word aligned, and may straddle pages. */
typedef uint32_t alias_word __attribute__((may_alias));
static int row_diff(const void *a,const void *b,unsigned n)
{
    if(((uintptr_t)a|(uintptr_t)b|n)&3u) return memcmp(a,b,n)!=0;
    const alias_word *x=a,*y=b;
    for(unsigned i=0;i<n/4;i++) if(x[i]!=y[i]) return 1;
    return 0;
}

int wm_write(int pid,const void *buf,unsigned len)
{
    struct window *w=findwin(pid);
    if(!w || !w->video) return -EPIPE_;
    if(!len) return 0;
    if(len!=FB_BYTES) return -EINVAL_;
    const unsigned char *s=buf;
    unsigned width=DISPLAY_GEOMETRY_WIDTH(w->geometry),height=DISPLAY_GEOMETRY_HEIGHT(w->geometry);
    unsigned stride=2*width,first=height,end=0;
    int resized=w->geometry!=w->frame_geometry;
    /* Compare by row, splitting at page boundaries. No linear 40 KiB allocation,
     * scratch copy, rotation, or physical DMA for a client paint. */
    for(unsigned row=0;row<height;row++) {
        unsigned off=row*stride, left=stride;
        while(left) {
            unsigned pg=off/PAGE_SIZE, po=off%PAGE_SIZE, n=PAGE_SIZE-po;
            if(n>left)n=left;
            unsigned char *d=(unsigned char *)w->pages[pg]+po;
            if(resized || row_diff(d,s+off,n)) {
                w->rows[row>>5] |= 1u<<(row&31);
                memcpy(d,s+off,n); if(first>row)first=row; end=row+1;
            }
            off+=n; left-=n;
        }
    }
    if(resized){
        /* Publish geometry and full pixels together. Until this write the
         * retained frame, COPY and direct presenter use the prior layout. */
        w->frame_geometry=w->geometry;
        full_damage(w);++w->revision;
        notify(WM_CHANGE|WM_DAMAGE);
        if(direct_pid==pid)fb_present_kick();
        return (int)len;
    }
    if(end) {
        int was_clean=w->first>=w->end;
        if(was_clean || first<w->first)w->first=first;
        if(was_clean || end>w->end)w->end=end;
        w->revision++;
        if(direct_pid==pid) fb_present_kick();
        else if(was_clean) notify(WM_DAMAGE);
    }
    return (int)len;
}

int wm_next(struct wm_client *r)
{
    struct window *best=NULL;
    for(struct window *w=windows;w;w=w->next)
        if(w->video && (unsigned)w->pid>r->after && (!best || w->pid<best->pid)) best=w;
    if(!best) return 0;
    struct proc *p=proc_by_pid(best->pid);
    if(!p) return -ENOENT_;
    unsigned after=r->after;
    memset(r,0,sizeof *r); r->after=after; r->pid=p->pid; r->pgid=p->pgid;
    r->revision=best->revision;
    memcpy(r->name,p->name,sizeof p->name); r->name[sizeof p->name]=0;
    if(best->end>best->first) { r->dy=best->first; r->dw=DISPLAY_GEOMETRY_WIDTH(best->frame_geometry); r->dh=best->end-best->first; }
    return 1;
}

int wm_get_geometry(int pid)
{
    struct window *w=findwin(pid);
    return w && w->video ? (int)w->geometry : -ENOENT_;
}

int wm_set_geometry(int pid,unsigned geometry)
{
    struct window *w=findwin(pid);
    if(!w || !w->video)return -EPIPE_;
    if(!geometry_valid(geometry))return -EINVAL_;
    w->geometry=geometry;
    return 0;
}

int wm_published_geometry(int pid)
{
    struct window *w=findwin(pid);
    return w && w->video ? (int)w->frame_geometry : -ENOENT_;
}

unsigned wm_copy_bytes(const struct wm_copy *r)
{
    int g=wm_published_geometry((int)r->pid);
    if(g<0)return 0;
    unsigned width=DISPLAY_GEOMETRY_WIDTH(g),height=DISPLAY_GEOMETRY_HEIGHT(g);
    if(!r->w || !r->h || r->x>=width || r->y>=height ||
       r->w>width-r->x || r->h>height-r->y || r->stride<r->w || r->stride>HEIGHT)return 0;
    return ((r->h-1)*r->stride+r->w)*2;
}

int wm_copy(const struct wm_copy *r)
{
    struct window *w=findwin((int)r->pid);
    if(!w || !w->video) return -ENOENT_;
    if(direct_pid==w->pid) return -EBUSY_;
    if(!wm_copy_bytes(r)) return -EINVAL_;
    unsigned width=DISPLAY_GEOMETRY_WIDTH(w->frame_geometry);
    unsigned char *out=(void *)r->pixels;
    for(unsigned row=0;row<r->h;row++) {
        unsigned off=((r->y+row)*width+r->x)*2, left=r->w*2;
        unsigned char *d=out+row*r->stride*2;
        while(left) {
            unsigned po=off%PAGE_SIZE,n=PAGE_SIZE-po;
            if(n>left)n=left;
            memcpy(d,(const unsigned char *)w->pages[off/PAGE_SIZE]+po,n);
            off+=n; d+=n; left-=n;
        }
    }
    if(w->first<w->end) {
        if(!r->x && r->w==width && r->y<=w->first && r->y+r->h>=w->end) {
            ack_damage(w);
        } else notify(WM_DAMAGE);
    }
    return 0;
}

int wm_take_activation(void)
{
    int pid=activation;
    activation=0;
    if(!pid || !tty_foreground_child(proc_by_pid(pid),focused))return 0;
    return pid;
}

int wm_focus(uint32_t id)
{
    struct window *w=id?findwin((int)id):NULL;
    if(id && (!w || !w->video)) return -ENOENT_;
    if((uint32_t)focused==id)return 0;
    activation=0;
    wm_direct_cancel();
    struct window *old=findwin(focused);
    if(old) {
        old->head=old->count=0;
        if(old->input) { old->reset=1; proc_input_wake(old->pid); }
        proc_fb_wake(old->pid);
    }
    focused=(int)id; ++text_generation;
    if(w) { full_damage(w); notify(WM_DAMAGE); }
    return 0;
}

int wm_direct(unsigned pid)
{
    if(!wm_owner || fb_owner!=wm_owner) return -EACCES_;
    if(!pid) { wm_direct_cancel(); return 0; }
    struct window *w=findwin((int)pid);
    if(!w || !w->video) return -ENOENT_;
    if((unsigned)focused!=pid) return -EACCES_;
    if(direct_pid==w->pid) return 0;
    direct_pid=w->pid;
    full_damage(w);
    fb_present_kick();
    return 0;
}

int wm_direct_active(void)
{
    struct window *w=direct_pid==focused?findwin(direct_pid):NULL;
    return wm_owner && fb_owner==wm_owner && w && w->video;
}

void wm_output_changed(void)
{
    if(wm_direct_active()) { full_damage(findwin(direct_pid)); fb_present_kick(); }
    if(wm_owner)notify(WM_CHANGE);
}

int wm_direct_pending(void)
{
    struct window *w=direct_pid==focused?findwin(direct_pid):NULL;
    return wm_owner && fb_owner==wm_owner && w && w->video && w->first<w->end;
}

int wm_direct_prepare(void)
{
    if(!wm_direct_pending()) return 0;
    struct window *w=findwin(direct_pid);
    int rc=fb_write_pages(w->pages,w->rows,w->frame_geometry);
    if(!rc) ack_damage(w);
    return rc;
}

int wm_signal(const struct wm_signal *s)
{
    struct window *w=findwin((int)s->pid);
    struct proc *p=w?proc_by_pid(w->pid):NULL,*server=proc_by_pid(wm_owner);
    if(!p || !w->video || !server) return -ENOENT_;
    if(!wm_descendant(p)||p->pgid==server->pgid) return -EACCES_;
    if(s->signal!=SIGINT && s->signal!=SIGTERM && s->signal!=SIGHUP && s->signal!=SIGKILL) return -EINVAL_;
    proc_signal_group_member(p->pid,s->signal);
    return 0;
}

int wm_send_key(const struct input_event *e)
{
    if(e->type!=INPUT_PRESS && e->type!=INPUT_RELEASE && e->type!=INPUT_DROPPED && e->type!=INPUT_TEXT)return -EINVAL_;
    struct window *w=findwin(focused);
    if(!w || !w->input)return -ENODEV_;
    if(e->type==INPUT_TEXT){
        if(!(w->routes&INPUT_ROUTE_TEXT)||e->key<32||e->key>126)return -EINVAL_;
        if(w->count==NKEYS||w->reset)return -EAGAIN_;
    }
    if(e->type==INPUT_DROPPED){ w->head=w->count=0; w->reset=1; }
    else {
        if(w->count==NKEYS){ w->head=(w->head+1)%NKEYS; w->count--; w->reset=1; }
        /* Preserve the original key timestamp across compositor scheduling.
         * Its owner already controls input timing for its own clients. */
        w->keys[(w->head+w->count++)%NKEYS]=*e;
    }
    proc_input_wake(w->pid);
    return 0;
}

int wm_input_pending(int pid)
{
    struct window *w=findwin(pid);
    return w && w->input && (w->count||w->reset);
}

int wm_set_routes(int pid,unsigned flags)
{
    struct window *w=findwin(pid);
    if(!w || !w->input)return -EPIPE_;
    if(flags & ~(INPUT_ROUTE_HASH|INPUT_ROUTE_INTERRUPT|INPUT_ROUTE_FN|INPUT_ROUTE_TEXT))return -EINVAL_;
    if(pid==focused && ((w->routes^flags)&INPUT_ROUTE_TEXT))++text_generation;
    w->routes=flags; return 0;
}

int wm_text_target(struct uinput_target *target)
{
    struct window *w=findwin(focused);
    if(!w||!w->video||!w->input||!(w->routes&INPUT_ROUTE_TEXT))return -ENODEV_;
    *target=(struct uinput_target){(uint32_t)focused,text_generation};
    return 0;
}

int wm_text(const struct uinput_text *text)
{
    struct uinput_target t;
    if(wm_text_target(&t)<0||t.pid!=text->target.pid||t.generation!=text->target.generation)return -EPIPE_;
    if(text->codepoint<32||text->codepoint>126)return -EINVAL_;
    struct input_event e={INPUT_TEXT,text->codepoint,uptime_ms};
    return wm_send_key(&e);
}

int wm_input_target_pid(void)
{
    struct window *w=findwin(focused);
    return w && w->input ? focused : input_owner;
}
unsigned wm_hash_routing(void)
{
    struct window *w=findwin(focused);
    return w && w->input ? w->routes : input_routing;
}

int wm_read(int pid,void *buf,unsigned len)
{
    struct window *w=findwin(pid);
    if(!w || !w->input) return -EPIPE_;
    if(len<sizeof(struct input_event)) return -EINVAL_;
    struct input_event e;
    if(w->reset){w->reset=0; e=(struct input_event){INPUT_DROPPED,0,uptime_ms};}
    else if(w->count){e=w->keys[w->head]; w->count--; w->head=(w->head+1)%NKEYS;}
    else if(w->tick){w->tick=0; e=(struct input_event){INPUT_TICK,0,uptime_ms};}
    else return -EAGAIN_;
    memcpy(buf,&e,sizeof e); return sizeof e;
}

int wm_set_immediate(int pid,unsigned enabled)
{
    struct window *w=findwin(pid);
    if (!w || !w->video) return -EPIPE_;
    if (enabled>1) return -EINVAL_;
    w->immediate=(unsigned char)enabled;
    /* A visible client's request is combined with the server's own
     * presentation policy by fb_write. Wake a server with existing damage. */
    if (enabled && focused==pid && w->first<w->end) {
        if(direct_pid==pid) fb_present_kick(); else notify(WM_DAMAGE);
    }
    return 0;
}

int wm_keep_awake_set(int pid,unsigned enabled)
{
    struct window *w=findwin(pid);
    if(!w || !w->video)return -EPIPE_;
    if(enabled>1)return -EINVAL_;
    w->keep_awake=(unsigned char)enabled;
    return 0;
}
int wm_keep_awake_get(int pid)
{
    struct window *w=findwin(pid);
    return w&&w->video ? w->keep_awake : -EPIPE_;
}
int wm_idle_inhibitor(void)
{
    struct window *w=findwin(focused);
    if(!wm_owner || fb_owner!=wm_owner || !w || !w->video)return -1;
    if(!w->keep_awake)return 0;
    struct proc *p=proc_by_pid(w->pid);
    return p && p->state!=PROC_STOPPED && p->state!=PROC_ZOMBIE &&
           p->state!=PROC_UNUSED ? w->pid : 0;
}
int wm_focus_immediate(void)
{
    struct window *w=findwin(focused);
    return w && w->video && w->immediate;
}

int wm_writable(int pid)
{
    struct window *w=findwin(pid);
    /* WRITE means a submit will not replace an unconsumed frame. This holds
     * for background surfaces too: clients opting into this wait can sleep
     * while hidden. Ordinary writes retain latest-frame semantics. */
    return w && w->video && w->first>=w->end;
}

void wm_clock(void)
{
    for(struct window *w=windows;w;w=w->next) if(w->input && !w->tick){
        w->tick=1; proc_input_wake(w->pid);
    }
}
void wm_child_exit(int parent){ if(wm_owner && wm_owner==parent)notify(WM_CHANGE); }
void wm_physical_key(void){ if(wm_owner)proc_wm_wake(wm_owner); }
unsigned wm_events(void)
{
    unsigned bits=pending; pending=0;
    return bits | (input_keys_pending()?WM_KEYS:0);
}
