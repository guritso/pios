/* Volatile swap for user pages. No NOR or raw-LBA allocation. The SD
 * backing file is never reopened after a media error while pages depend
 * on it. Kernel, IRQ, MMU tables and DMA memory must not be passed here. */
#include "pios/memory.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "pios.h"
#include "pios/fd.h"
#include "pios/layout.h"
#include "pios/proc.h"
#include "pios/storage.h"
#include "pios/swap.h"

#if !FF_FS_LOCK
#error "Swap needs the FatFs exclusive writer lock."
#endif

enum {
    RAM_MAX_KIB = 256, SLAB_KIB = 4, CELL = 64, NCELL = 62,
    NSLAB = RAM_MAX_KIB / SLAB_KIB,
    SD_NR = 2048, SD_TAG = 0x10000,
    HDR_BYTES = 512, FILE_CAP = HDR_BYTES + SD_NR * PAGE_SIZE,
    MAX_PACK = NCELL * CELL - 8
};
static const uint8_t signature[HDR_BYTES] =
    "PiOS volatile swap v1\r\nARM pages:4096 slots:2048 header:512\r\n";

struct slab {
    uint32_t used[2], heads[2];
    /* Records occupy runs of 64-byte cells. Their starting cell never
     * moves; releasing the last record returns the whole slab to the heap. */
    uint8_t data[NCELL * CELL];
};
struct slab_ref {
    struct slab *slab;
    unsigned bytes;
};
struct ram_tier {
    uint16_t dict[256];
    unsigned slabs, kib, pages, bytes;
    struct slab_ref refs[];
};
struct sd_tier {
    FIL file;
    char path[PATH_CAP];
    unsigned pages, slots, write_limit, bitwords;
    int io_error;
    /* Bitmap followed by the checksums. Allocate only for configured slots. */
    uint32_t data[];
};
static struct ram_tier *ram;
static struct sd_tier *sd;
static int sd_pinned;
#define SWAP_ENTRY __attribute__((noinline, used))

#include "../vendor/fpdoom/fpdoom/libc/chunk.h"
/* Preserve one usable 32 KiB chunk for shells/FS/kernel,
 * even if the compressed pool has not reached its own ceiling yet. */
static void *try_heap(unsigned bytes, unsigned *charged)
{
#ifdef __arm__
    const unsigned hdr = sizeof(struct _mchunk);
    if (!heap_base || heap_bytes < hdr * 4 || heap_bytes > 4 * 1024 * 1024 ||
        heap_base > UINTPTR_MAX - heap_bytes) return NULL;
    uintptr_t cur = heap_base, end = heap_base + heap_bytes - hdr;
    unsigned want = (bytes + hdr + sizeof(void *) - 1) & ~(sizeof(void *) - 1);
    unsigned largest = 0, second = 0;
    while (cur < end) {
        intptr_t tag;
        memcpy(&tag, (const void *)(cur + hdr - sizeof(intptr_t)), sizeof tag);
        unsigned size = tag < 0 ? 0u - (unsigned)tag : (unsigned)tag;
        if (size < hdr || size % sizeof(void *) || size > end-cur) return NULL;
        if (tag > 0) {
            if (size >= largest) { second = largest; largest = size; }
            else if (size > second) second = size;
        }
        cur += size;
    }
    if (cur != end || largest < want ||
        (largest - want < 32768u + hdr && second < 32768u + hdr)) return NULL;
    void *p = kmalloc(MEM_SWAP, bytes);
    if (p && charged) {
        intptr_t tag;
        memcpy(&tag, (const unsigned char *)p - sizeof(void *), sizeof tag);
        *charged = 0u - (unsigned)tag;
    }
    return p;
#else
    if (charged) *charged = bytes;
    return kmalloc(MEM_SWAP, bytes);
#endif
}

static unsigned getbit(const uint32_t *map, unsigned i)
{
    return (map[i >> 5] >> (i & 31)) & 1u;
}
static void setbit(uint32_t *map, unsigned i, unsigned val)
{
    uint32_t bit = (uint32_t)1 << (i & 31);
    if (val) map[i >> 5] |= bit;
    else map[i >> 5] &= ~bit;
}

static uint32_t checksum(const uint8_t *p)
{
    /* Integrity only: detects stale slots/torn images, not authentication. */
    uint32_t h = 2166136261u;
    for (unsigned i = 0; i < PAGE_SIZE; ++i) h = (h ^ p[i]) * 16777619u;
    return h;
}

static unsigned literals(uint8_t *d, unsigned w, const uint8_t *p, unsigned n)
{
    if (!n) return w;
    if (w+n+1 > MAX_PACK) return MAX_PACK+1;
    if (d) {
        d[w] = (uint8_t)(n-1);
        memcpy(d+w+1, p, n);
    }
    return w+n+1;
}

/* Page-local LZ: 1..128 literals or 4..130 bytes copied from a previous
 * position. With no destination this measures the record, so no extra
 * 4 KiB workspace is needed while the device is under memory pressure. */
static unsigned pack_page(const uint8_t *p, uint8_t *d)
{
    unsigned i = 1;
    while (i < PAGE_SIZE && p[i] == p[0]) ++i;
    if (i == PAGE_SIZE) {
        if (d) { d[0] = 128; d[1] = p[0]; }
        return 2;
    }
    memset(ram->dict, 0xff, sizeof ram->dict);
    unsigned w = 0, lit = 0;
    i = 0;
    while (i < PAGE_SIZE) {
        unsigned n = 0, pos = 0;
        if (i+3 < PAGE_SIZE) {
            unsigned h = (p[i]*131u + p[i+1]*37u + p[i+2]) & 255;
            pos = ram->dict[h]; ram->dict[h] = (uint16_t)i;
            if (pos < i) {
                unsigned end = PAGE_SIZE-i < 130 ? PAGE_SIZE-i : 130;
                while (n < end && p[pos+n] == p[i+n]) ++n;
            }
        }
        if (n >= 4) {
            w = literals(d,w,p+lit,i-lit);
            if (w+3 > MAX_PACK) return 0;
            if (d) {
                unsigned dist = i-pos;
                d[w] = (uint8_t)(128+(n-3));
                d[w+1] = (uint8_t)dist; d[w+2] = (uint8_t)(dist>>8);
            }
            w += 3;
            i += n; lit=i;
        } else if (++i-lit == 128) {
            w = literals(d,w,p+lit,128);
            if (w > MAX_PACK) return 0;
            lit=i;
        }
    }
    w = literals(d,w,p+lit,i-lit);
    return w <= MAX_PACK ? w : 0;
}

static int unpack_page(const uint8_t *p, unsigned n, uint8_t *d)
{
    if (n == 2 && p[0] == 128) { memset(d,p[1],PAGE_SIZE); return 1; }
    unsigned i=0, w=0;
    while (i < n) {
        unsigned tag=p[i++], len;
        if (tag < 128) {
            len=tag+1;
            if (len > n-i || len > PAGE_SIZE-w) return 0;
            memcpy(d+w,p+i,len); w+=len; i+=len;
        } else {
            if (tag == 128 || n-i < 2) return 0;
            len=(tag&127)+3;
            unsigned dist=(unsigned)p[i] | ((unsigned)p[i+1]<<8); i+=2;
            if (!dist || dist > w || len > PAGE_SIZE-w) return 0;
            for (unsigned j=0; j<len; ++j,++w) d[w]=d[w-dist];
        }
    }
    return w == PAGE_SIZE;
}

int swap_is_enabled(void) { return ram || sd; }
int swap_sd_pinned(void) { return sd_pinned; }
const char *swap_sd_path(void) { return sd ? sd->path : NULL; }

static int size_allowed(unsigned kib, unsigned maximum)
{
    return kib && kib <= maximum && kib % SLAB_KIB == 0;
}

int swap_enable_ram(unsigned kib)
{
    if (!size_allowed(kib,RAM_MAX_KIB)) return -EINVAL_;
    if (ram) return ram->kib == kib ? 0 : -EBUSY_;
    unsigned count=kib/SLAB_KIB;
    unsigned bytes=sizeof *ram+count*sizeof ram->refs[0];
    struct ram_tier *t=try_heap(bytes,NULL);
    if (!t) return -ENOMEM_;
    memset(t,0,bytes);
    t->slabs=count; t->kib=kib; ram=t;
    return 0;
}

static unsigned lower(unsigned c)
{
    return c >= 'A' && c <= 'Z' ? c + ('a'-'A') : c;
}

static int same_path(const char *a, const char *b)
{
    while (*a && *b && lower((unsigned char)*a) == lower((unsigned char)*b)) {
        ++a; ++b;
    }
    return !*a && !*b;
}

/* Successful activation owns the FatFs write lock. Only a PiOS header
 * authorizes reuse, and its slots remain invalid until written this boot.
 * Old files may be larger than the newly configured capacity. */
static int swap_file_open(FIL *file, const char *path)
{
    FRESULT rc=f_open(file,path,FA_READ|FA_WRITE|FA_OPEN_EXISTING);
    int creating=rc == FR_NO_FILE;
    if (creating) rc=f_open(file,path,FA_READ|FA_WRITE|FA_CREATE_NEW);
    if (rc) {
        klog("swap","SD open",fs_error(rc));
        return rc == FR_LOCKED ? -EBUSY_ : fs_errno(rc);
    }
    int err=0;
    UINT done=0;
    if (creating) {
        rc=f_write(file,signature,HDR_BYTES,&done);
        if (!rc && done != HDR_BYTES) err=-ENOSPC_;
        if (!rc && !err) rc=f_sync(file);
    } else {
        FSIZE_t size=f_size(file);
        if (size < HDR_BYTES || size > FILE_CAP || size % HDR_BYTES) err=-EEXIST_;
        if (!err) {
            uint8_t header[HDR_BYTES];
            rc=f_read(file,header,HDR_BYTES,&done);
            if (!rc && (done != HDR_BYTES || memcmp(header,signature,HDR_BYTES))) err=-EEXIST_;
        }
    }
    if (!rc && !err) return 0;
    if (rc) err=fs_errno(rc);
    klog("swap","SD header",err == -EEXIST_ ? "not a PiOS swap file" : errno_text(err));
    FRESULT closed=f_close(file);
    if (creating && err == -ENOSPC_ && closed == FR_OK)
        (void)f_unlink(path);
    return err;
}

int swap_enable_sd(const char *path, unsigned kib)
{
    char canonical[PATH_CAP], native[PATH_CAP];
    if (!size_allowed(kib,SD_NR * (PAGE_SIZE/1024)) || !path || path[0] != '/')
        return -EINVAL_;
    unsigned len=0;
    while (len<PATH_CAP && path[len]) ++len;
    if (!len || len == PATH_CAP || path[len-1] == '/' ||
        !vfs_canon("/",path,canonical) || strncmp(canonical,"/sd/",4) || !canonical[4])
        return -EINVAL_;
    unsigned slots=kib/(PAGE_SIZE/1024);
    if (sd) {
        if (sd->slots != slots || !same_path(sd->path,canonical)) return -EBUSY_;
        return sd->io_error ? -EIO_ : 0;
    }
    if (copy_busy() || sd_pinned) return -EBUSY_;
    int err=sd_swap_health();
    if (err < 0) return err;
    unsigned bitwords=(slots+31)/32;
    unsigned bytes=sizeof *sd+(bitwords+slots)*sizeof(uint32_t);
    struct sd_tier *t=try_heap(bytes,NULL);
    if (!t) return -ENOMEM_;
    memset(t,0,bytes);
    strcpy(t->path,canonical);
    t->slots=t->write_limit=slots; t->bitwords=bitwords;
    native[0]='1'; native[1]=':';
    strcpy(native+2,canonical+3);
    sd_pinned=1; /* guard create/header writes, and veto an eject */
    err=swap_file_open(&t->file,native);
    if (err < 0) {
        sd_pinned=0; free(t);
        return err;
    }
    sd=t;
    return 0;
}

int swap_disable(void)
{
    if ((ram && ram->pages) || (sd && sd->pages)) return -EBUSY_;
    FRESULT rc=sd ? f_close(&sd->file) : FR_OK;
    /* A failed medium might need explicit eject/remount to clear an invalid
     * FatFs object. Nothing live depends on it once occupancy reaches 0. */
    free(sd); sd=NULL; sd_pinned=0;
    free(ram); ram=NULL;
    return fs_errno(rc);
}

static unsigned store_ram(const uint8_t *page, unsigned len, uint32_t sum)
{
    unsigned cells=(len+8+CELL-1)/CELL, hole=ram->slabs;
    for (unsigned b=0; b<=ram->slabs; ++b) {
        struct slab *sl;
        if (b == ram->slabs) {
            if (hole == ram->slabs) break;
            unsigned charge=0;
            sl=try_heap(sizeof *sl,&charge);
            if (!sl) break;
            if (charge > PAGE_SIZE || ram->bytes+charge > ram->kib*1024) {
                free(sl); break;
            }
            memset(sl,0,sizeof *sl);
            ram->refs[hole]=(struct slab_ref){sl,charge};
            ram->bytes+=charge;
        } else {
            sl=ram->refs[b].slab;
            if (!sl) { if (hole == ram->slabs) hole=b; continue; }
        }
        unsigned run=0;
        for (unsigned c=0; c<NCELL; ++c) {
            run=getbit(sl->used,c) ? 0 : run+1;
            if (run < cells) continue;
            unsigned first=c+1-cells;
            uint8_t *data=sl->data+first*CELL;
            data[0]=(uint8_t)len; data[1]=(uint8_t)(len>>8);
            data[2]=(uint8_t)cells; data[3]=0;
            memcpy(data+4,&sum,4);
            if (len == 2) {
                data[8]=128; data[9]=page[0];
            } else {
                (void)pack_page(page,data+8);
            }
            for (unsigned k=first; k<=c; ++k) setbit(sl->used,k,1);
            setbit(sl->heads,first,1);
            ++ram->pages;
            return 1+(b == ram->slabs ? hole : b)*64+first;
        }
    }
    return 0;
}

#if defined(__arm__) || defined(PIOS_TEST_DMA)
/* One serialized card, two stable pages. A fault may itself reclaim a
 * frame, so a completed read must survive a subsequent write submission.
 * No DMA request owns a pointer into a process or an evictable frame. */
static struct {
    unsigned reading, writing;
    int status, active;
    uint8_t in[PAGE_SIZE], out[PAGE_SIZE];
} io;

struct swap_dma_stats swap_dma;

static int finish_io(int wait)
{
    if (!io.active) return 0;
    if (wait && io.status>0) ++swap_dma.waits;
    int result=sd_swap_poll(&io.status,wait);
    if (result>0) return 1;
    io.active=0;
    if (result<0) {
        ++swap_dma.failures;
        sd->io_error=1;
        if (!io.writing) io.reading=0;
        klog("swap","DMA",io.writing ? "write failed; retained" : "read failed");
    } else if (io.writing) io.writing=0;
    return 0;
}

int swap_busy(void) { return finish_io(0); }

/* Called before allocating a frame for a user translation fault. Retry
 * the same instruction after the scheduler has serviced the controller. */
int swap_prefetch(unsigned h)
{
    if (!sd || h<SD_TAG || h-SD_TAG>=sd->slots ||
        !getbit(sd->data,h-SD_TAG) || sd->io_error || io.writing==h) return 0;
    if (finish_io(0)) return 1;
    if (io.reading || sd->io_error) return 0;
    int rc=sd_swap_submit(&sd->file,HDR_BYTES+(h-SD_TAG)*PAGE_SIZE,NULL,io.in,&io.status);
    if (rc<0) sd->io_error=1;
    if (rc<=0) return 0;
    ++swap_dma.reads;
    io.reading=h;
    io.active=1;
    return 1;
}

static int writeback(unsigned slot, FSIZE_t at, const void *page)
{
    if (at+PAGE_SIZE>f_size(&sd->file) || platform!=VITA_BOARD) return 0;
    memcpy(io.out,page,PAGE_SIZE);
    int rc=sd_swap_submit(&sd->file,at,io.out,NULL,&io.status);
    if (rc>0) {
        io.active=1;
        ++swap_dma.writes;
        io.writing=SD_TAG+slot;
    }
    return rc;
}
#endif

SWAP_ENTRY unsigned swap_store(const void *page)
{
    if (!page || (!ram && (!sd || sd->io_error))) return 0;
    uint32_t sum=checksum(page);
    unsigned len=ram ? pack_page(page,NULL) : 0;
    if (len) {
        unsigned id=store_ram(page,len,sum);
        if (id) return id;
    }
#if defined(__arm__) || defined(PIOS_TEST_DMA)
    finish_io(1);
#endif
    if (!sd || sd->io_error) return 0;
    unsigned slot=0;
    while (slot<sd->write_limit && getbit(sd->data,slot)) ++slot;
    if (slot == sd->write_limit) return 0;
    FSIZE_t at=HDR_BYTES+slot*PAGE_SIZE;
#if defined(__arm__) || defined(PIOS_TEST_DMA)
    int queued=writeback(slot,at,page);
    if (queued<0) {
        sd->io_error=1;
        klog("swap","SD submit","failed");
        return 0;
    }
    if (queued) goto publish;
#endif
    FSIZE_t oldsize=f_size(&sd->file);
    UINT n=0;
    FRESULT rc=f_lseek(&sd->file,at);
    if (!rc && f_tell(&sd->file) == at) rc=f_write(&sd->file,page,PAGE_SIZE,&n);
    if (!rc) {
        /* An out-of-space short write is not a live slot. Roll back only
         * our exclusively held file's newly grown suffix, and sync the FAT.
         * Never attempt compensating writes after an actual I/O fault. */
        if (n != PAGE_SIZE && f_size(&sd->file) > oldsize) {
            rc=f_lseek(&sd->file,oldsize);
            if (!rc && f_tell(&sd->file)==oldsize) rc=f_truncate(&sd->file);
            else if (!rc) rc=FR_INT_ERR;
        }
        if (!rc) rc=f_sync(&sd->file);
    }
    if (rc || n != PAGE_SIZE) {
        if (!rc) { sd->write_limit=slot; klog("swap","SD","full"); }
        else { sd->io_error=1; klog("swap","SD write",fs_error(rc)); }
        return 0;
    }
#if defined(__arm__) || defined(PIOS_TEST_DMA)
publish:
#endif
    setbit(sd->data,slot,1);
    sd->data[sd->bitwords+slot]=sum; ++sd->pages;
    return SD_TAG+slot;
}

static uint8_t *ram_rec(unsigned h)
{
    if (!ram || !h || h > ram->slabs*64) return NULL;
    unsigned b=(h-1)/64,c=(h-1)%64;
    struct slab *sl=ram->refs[b].slab;
    return sl && c<NCELL && getbit(sl->heads,c) ? sl->data+c*CELL : NULL;
}

SWAP_ENTRY int swap_load(unsigned h, void *page)
{
    if (!page) return -EINVAL_;
    if (sd && h >= SD_TAG && h-SD_TAG < sd->slots && getbit(sd->data,h-SD_TAG)) {
        unsigned slot=h-SD_TAG;
#if defined(__arm__) || defined(PIOS_TEST_DMA)
        if (io.writing==h || io.reading==h) {
            if (io.writing==h) memcpy(page,io.out,PAGE_SIZE);
            else {
                finish_io(1);
                if (io.reading!=h) return -EIO_;
                memcpy(page,io.in,PAGE_SIZE);
                io.reading=0;
            }
            if (checksum(page)==sd->data[sd->bitwords+slot]) return 0;
            sd->io_error=1;
            klog("swap","DMA","checksum");
            return -EIO_;
        }
#endif
        FSIZE_t at=HDR_BYTES+slot*PAGE_SIZE;
        UINT n=0;
        FRESULT rc=f_lseek(&sd->file,at);
        if (!rc && f_tell(&sd->file)==at) rc=f_read(&sd->file,page,PAGE_SIZE,&n);
        if (rc || n != PAGE_SIZE || checksum(page) != sd->data[sd->bitwords+slot]) {
            if (!sd->io_error)
                klog("swap","SD read",rc ? fs_error(rc) : n != PAGE_SIZE ? "short" : "checksum");
            sd->io_error=1;
            return -EIO_;
        }
        return 0;
    }
    uint8_t *r=ram_rec(h);
    if (!r) return -EINVAL_;
    unsigned len=(unsigned)r[0] | ((unsigned)r[1]<<8);
    unsigned avail=NCELL-((h-1)%64);
    uint32_t sum;
    memcpy(&sum,r+4,4);
    if (!r[2] || r[2]>avail || !len || len>r[2]*CELL-8 ||
        !unpack_page(r+8,len,page) || checksum(page) != sum) return -EIO_;
    return 0;
}

SWAP_ENTRY void swap_drop(unsigned h)
{
    if (sd && h >= SD_TAG && h-SD_TAG < sd->slots && getbit(sd->data,h-SD_TAG)) {
        unsigned slot=h-SD_TAG;
#if defined(__arm__) || defined(PIOS_TEST_DMA)
        if (h==io.writing || h==io.reading) {
            finish_io(1);
            if (h==io.writing) io.writing=0;
            if (h==io.reading) io.reading=0;
        }
#endif
        setbit(sd->data,slot,0); sd->data[sd->bitwords+slot]=0; --sd->pages;
        return;
    }
    uint8_t *r=ram_rec(h);
    if (!r) return;
    unsigned b=(h-1)/64,c=(h-1)%64,cells=r[2];
    if (!cells || cells>NCELL-c) return;
    struct slab_ref *ref=&ram->refs[b];
    struct slab *sl=ref->slab;
    setbit(sl->heads,c,0);
    for (unsigned k=0; k<cells; ++k) setbit(sl->used,c+k,0);
    --ram->pages;
    if (!(sl->heads[0] | sl->heads[1])) {
        free(sl); ram->bytes-=ref->bytes; *ref=(struct slab_ref){0};
    }
}

SWAP_ENTRY void swap_stats(unsigned out[5])
{
    out[0]=ram ? ram->pages*(PAGE_SIZE/1024) : 0;
    out[1]=ram ? (ram->bytes+1023)/1024 : 0;
    out[2]=ram ? ram->kib : 0;
    out[3]=sd ? sd->pages*(PAGE_SIZE/1024) : 0;
    out[4]=sd ? sd->slots*(PAGE_SIZE/1024) : 0;
}
