#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include "pios/proc.h"
static unsigned allocated,limit=100;
static void *sample_allocate_page(void){if(allocated==limit)return 0;allocated++;return calloc(1,4096);}
#include "rows.h"
static void populate(unsigned n,unsigned time){for(unsigned i=1;i<=n;i++){struct procstat p={.pid=i,.timed=1,.when=time,.ms=time*i/400};sample_add(&p);}}
int main(void){sample_begin();populate(300,1000);assert(!allocation_failed&&allocated>1);unsigned n=0;for(struct row *r=sorted;r;r=r->next){assert(r->cpu==-1);n++;}assert(n==300);unsigned old=allocated;sample_begin();populate(300,2000);int prev=1001;n=0;for(struct row *r=sorted;r;r=r->next){assert(r->cpu<=prev);prev=r->cpu;n++;}assert(n==300&&sorted->p.pid==300&&allocated==old);limit=allocated;sample_begin();populate(10000,3000);assert(allocation_failed);puts("Monitor dynamic samples: >128, sorted, reused, allocation exhaustion detected");while(pages){struct row_page *n=pages->next;free(pages);pages=n;}return 0;}
