/* Before automatic deletion, prove cluster ownership from the card's live
 * directory graph. Matching FAT mirrors alone do NOT detect a cross-link
 * left by a torn rename (e.g. scratch ELF -> persistent package). Inspect
 * only FAT and directory sectors; never read file contents or repair.
 *
 * Bounded bitmap windows avoid a card-sized allocation on a 4 MiB system.
 * Oversized cards cost additional read-only passes, not additional RAM.
 * A changed SD write epoch restarts the proof rather than certifying a
 * mixed snapshot. This background work is not a boot dependency. */
enum { AUDIT_BYTES=16384, AUDIT_DEPTH=12 };
struct audit_dir {
    DWORD first,cl,parent;
    unsigned sec,slot;
    int fixed,ended;
};
static struct {
    BYTE *bits;
    unsigned bytes, serial, idle, depth;
    DWORD base, limit, verify, visited, file, remaining;
    LBA_t cached;
    struct audit_dir dir[AUDIT_DEPTH];
    BYTE buf[512];
} audit;

static void audit_end(void)
{
    if (audit.bits) free(audit.bits);
    audit.bits=NULL;
}

static int audit_mark(DWORD cl)
{
    FATFS *fs=&volumes[SD];
    if (cl<2 || cl>=fs->n_fatent || ++audit.visited>fs->n_fatent-2) return -EIO_;
    if (cl>=audit.base && cl<audit.limit) {
        unsigned i=cl-audit.base;
        BYTE mask=(BYTE)(1u<<(i&7));
        if (audit.bits[i>>3]&mask) return -EIO_; /* also catches cyclic chains */
        audit.bits[i>>3]|=mask;
    }
    return 0;
}

static int audit_pass(DWORD base)
{
    FATFS *fs=&volumes[SD];
    memset(audit.bits,0,audit.bytes);
    audit.visited=audit.file=audit.verify=0;
    audit.cached=(LBA_t)-1;
    audit.base=base;
    audit.limit=fs->n_fatent-base>audit.bytes*8u ? base+audit.bytes*8u : fs->n_fatent;
    struct audit_dir *d=&audit.dir[0];
    *d=(struct audit_dir){0};
    audit.depth=1;
    if (fs->fs_type!=FS_FAT32) { d->fixed=1; return 0; }
    d->first=d->cl=fs->dirbase;
    return audit_mark(d->cl);
}
static int audit_begin(void)
{
    FATFS *fs=&volumes[SD];
    DWORD size=(fs->n_fatent-2+7)/8;
    audit.bytes=size>AUDIT_BYTES ? AUDIT_BYTES : size;
    audit.bits=kmalloc(MEM_FS,audit.bytes);
    if (!audit.bits) { klog("/tmp","cleanup deferred","bounded RAM unavailable");return 0; }
    audit.serial=sd_write_serial;
    audit.idle=3;
    if (audit_pass(2)<0) { audit_end(); return 0; }
    return 1;
}

static int audit_next(DWORD cl,DWORD *next)
{
    FATFS *fs=&volumes[SD];
    DWORD eoc=fs->fs_type==FS_FAT12 ? 0xff8u : fs->fs_type==FS_FAT16 ? 0xfff8u : 0x0ffffff8u;
    if (f_gc_entry(fs,cl,next)) return -EIO_;
    if (*next>=eoc) { *next=0; return 0; }
    return *next>=2 && *next<fs->n_fatent ? 0 : -EIO_;
}
static unsigned rd16(const BYTE *p) { return p[0]|((unsigned)p[1]<<8); }
static DWORD rd32(const BYTE *p) { return rd16(p)|((DWORD)rd16(p+2)<<16); }

static int audit_step(void)
{
    FATFS *fs=&volumes[SD];
    if (sd_failed) return -EIO_;
    if (audit.serial!=sd_write_serial || fs->wflag) {
        audit.serial=sd_write_serial; audit.idle=3;
        return 0;
    }
    if (audit.idle) {
        if (--audit.idle) return 0;
        /* Invalidate stale FatFs/mirror cache before inspecting a new
         * stable snapshot, including after unrelated directory changes. */
        if (sd_health("/tmp audit")) return -EIO_;
        return audit_pass(2);
    }
    if (!audit.depth) {
        if (!audit.verify) audit.verify=audit.base;
        DWORD bad=fs->fs_type==FS_FAT12 ? 0xff7u : fs->fs_type==FS_FAT16 ? 0xfff7u : 0x0ffffff7u;
        /* Contiguous FAT entries: at most two FAT sectors this turn. */
        for (unsigned n=0;n<64 && audit.verify<audit.limit;n++,audit.verify++) {
            DWORD v=0, i=audit.verify-audit.base;
            if (f_gc_entry(fs,audit.verify,&v)) return -EIO_;
            unsigned marked=!!(audit.bits[i>>3]&(1u<<(i&7)));
            if (marked!=(v!=0 && v!=bad)) return -EIO_; /* orphan or free/bad in use */
        }
        if (audit.verify!=audit.limit) return 0;
        return audit.limit==fs->n_fatent ? 1 : audit_pass(audit.limit);
    }
    if (audit.file) {
        /* A fragmented file can touch a new FAT sector for every link. */
        for (unsigned i=0;i<8 && audit.file;i++) {
            DWORD next;
            if (audit_mark(audit.file)<0 || audit_next(audit.file,&next)<0) return -EIO_;
            if (!audit.remaining || (--audit.remaining==0)!=(next==0)) return -EIO_;
            audit.file=next;
        }
        return 0;
    }
    struct audit_dir *d=&audit.dir[audit.depth-1];
    if (d->ended || d->sec>=(d->fixed ? fs->n_rootdir/16u : fs->csize)) {
        DWORD next=0;
        if (!d->fixed && audit_next(d->cl,&next)<0) return -EIO_;
        if (!next) { audit.depth--; return 0; }
        if (audit_mark(next)<0) return -EIO_;
        d->cl=next; d->sec=d->slot=0;
        return 0;
    }
    LBA_t sector=d->fixed ? fs->dirbase+d->sec : fs->database+(d->cl-2)*fs->csize+d->sec;
    if (sector!=audit.cached) {
        if (read_sd_raw(sector,audit.buf)!=RES_OK) return -EIO_;
        audit.cached=sector;
    }
    do {
        unsigned slot=d->slot++;
        const BYTE *e=audit.buf+slot*32;
        BYTE attr=e[11];
        DWORD first=rd16(e+26);
        if (fs->fs_type==FS_FAT32) first|=(rd16(e+20)&0x0fffu)<<16;
        if (audit.depth>1 && d->cl==d->first && !d->sec && slot<2) {
            if (attr!=AM_DIR || memcmp(e,slot?"..         ":".          ",11) ||
                first!=(slot ? d->parent : d->first)) return -EIO_;
            continue;
        }
        if (!e[0]) { d->ended=1; break; }
        if (e[0]==0xe5 || attr==0x0f) continue; /* deleted and long-name slots */
        if (attr&0xc0 || e[0]=='.') return -EIO_;
        if (attr&0x08) { /* volume label, not a file */
            if (audit.depth!=1 || first || (attr&AM_DIR)) return -EIO_;
            continue;
        }
        if (attr&AM_DIR) {
            if (audit.depth>=AUDIT_DEPTH) return -E2BIG_; /* no blind subtree skip */
            if (audit_mark(first)<0) return -EIO_;
            for (unsigned i=0;i<audit.depth;i++)
                if (audit.dir[i].first==first) return -EIO_;
            struct audit_dir sub={.first=first,.cl=first,.parent=audit.depth==1 ? 0 : d->first};
            audit.dir[audit.depth++]=sub;
            break;
        }
        DWORD size=rd32(e+28);
        if (!size && !first) continue;
        if (!size || first<2 || first>=fs->n_fatent) return -EIO_;
        audit.file=first;
        audit.remaining=(size-1)/(fs->csize*512u)+1;
        break;
    } while (d->slot<16);
    if (d->slot==16) { d->slot=0; ++d->sec; }
    return 0;
}
