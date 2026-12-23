/* Process snapshots grow in anonymous pages. Each PID keeps its last sample;
 * the display list is a separate linked ordering of this generation's rows. */
struct row { struct procstat p; int cpu; unsigned generation; struct row *next; };
enum { ROW_PAGE_BYTES=4096, ROW_PAGE_N=(ROW_PAGE_BYTES-sizeof(void *))/sizeof(struct row) };
struct row_page { struct row_page *next; struct row items[ROW_PAGE_N]; };
_Static_assert(sizeof(struct row_page)<=ROW_PAGE_BYTES,"snapshot page");
static struct row_page *pages;
static struct row *sorted;
static unsigned generation;
static int allocation_failed;
static void sample_begin(void){
    if(++generation==0){ /* Avoid ambiguous equality on wrap. */
        for(struct row_page *p=pages;p;p=p->next)for(unsigned i=0;i<ROW_PAGE_N;i++)p->items[i].generation=0;
        generation=1;
    }
    sorted=0;allocation_failed=0;
}
static struct row *find_row(unsigned pid){
    for(struct row_page *p=pages;p;p=p->next)for(unsigned i=0;i<ROW_PAGE_N;i++){
        struct row *r=&p->items[i];if(r->generation&&r->p.pid==pid)return r;
    }
    return 0;
}
static struct row *sample_slot(unsigned pid){
    struct row *old=find_row(pid);if(old)return old;
    for(struct row_page *p=pages;p;p=p->next)for(unsigned i=0;i<ROW_PAGE_N;i++){
        struct row *r=&p->items[i];if(!r->generation||(unsigned)(generation-r->generation)>1)return r;
    }
    struct row_page *p=sample_allocate_page();if(!p){allocation_failed=1;return 0;}
    p->next=pages;pages=p;return p->items;
}
static void sample_add(const struct procstat *p){
    struct row *r=sample_slot(p->pid);if(!r)return;
    int load=-1;unsigned dt=p->when-r->p.when,work=p->ms-r->p.ms;
    if(p->timed&&r->generation&&r->p.pid==p->pid&&generation-r->generation==1&&dt>=100&&dt<=3600000&&work<=dt)
        load=(int)((work*1000u+dt/2)/dt);
    r->p=*p;r->cpu=load;r->generation=generation;
    struct row **at=&sorted;
    while(*at&&((*at)->cpu>load||((*at)->cpu==load&&(*at)->p.pid<p->pid)))at=&(*at)->next;
    r->next=*at;*at=r;
}
