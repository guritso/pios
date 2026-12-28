/* Included by block.c: private to its pinned, mirror-checked SD mount.
 * The session number alone has never proved ownership. A companion created
 * with FA_CREATE_NEW records the ID and directory's first cluster outside
 * /tmp, so a stale/foreign/legacy name cannot authorize recursive removal.
 * Both names are short FAT names; published markers do not appear in /tmp. */
#include "tmp_audit.inc"

struct tmp_mark {
    char magic[8];
    uint32_t id, first, guard_id, guard_first;
};
enum { GC_DEPTH=4, GC_KEEP=2 };
static struct {
    int active, file_open, audited;
    DWORD first;
    unsigned depth, id, len[GC_DEPTH], removed, deferred;
    char path[PATH_CAP];
    DIR dirs[GC_DEPTH];
    FIL file;
    FF_GC_WALK walk;
} gc;
static int gc_running(void) { return gc.active; }

static void mark_path(char path[24],unsigned id)
{ snprintf(path,24,"%s/M%07X",tmp_container_path,id); }

static FRESULT tmp_marker(unsigned id,DWORD cluster,int create)
{
    char name[24]; mark_path(name,id);
    struct tmp_mark expected={{'P','i','O','S','t','m','p','2'},id,cluster,~id,~cluster};
    FIL *f=&gc.file;
    FILINFO info;
    struct tmp_mark actual;
    if (!create) {
        FRESULT st=f_stat(name,&info);
        if (st) return st;
        if ((info.fattrib & (AM_DIR|AM_HID|AM_SYS|AM_RDO)) || info.altname[0] ||
            strcmp(info.fname,strrchr(name,'/')+1) || info.fsize!=sizeof actual) return FR_INVALID_OBJECT;
    }
    FRESULT fr=f_open(f,name,create ? FA_WRITE|FA_CREATE_NEW : FA_READ);
    if (fr) return fr;
    UINT n=0;
    if (create) {
        fr=f_write(f,&expected,sizeof expected,&n);
        if (!fr && n!=sizeof expected) fr=FR_DENIED;
    } else {
        fr=f_read(f,&actual,sizeof actual,&n);
        if (!cluster && !fr && n==sizeof actual && actual.first>=2 &&
            actual.first<tmp_container.obj.fs->n_fatent) {
            /* A vanished expired directory may leave its marker last. Never
             * use an orphan's recorded cluster to free anything. */
            expected.first=actual.first; expected.guard_first=~actual.first;
        }
        if (!fr && (n!=sizeof actual || memcmp(&actual,&expected,sizeof actual))) fr=FR_INVALID_OBJECT;
    }
    FRESULT closed=f_close(f);
    return fr ? fr : closed;
}

static FRESULT gc_remove_mark(unsigned id,DWORD first)
{
    FRESULT fr=tmp_marker(id,first,0);
    if (fr) return fr;
    char mark[24]; mark_path(mark,id);
    fr=f_open(&gc.file,mark,FA_WRITE|FA_OPEN_EXISTING);
    if (fr) return fr;
    memset(&gc.walk,0,sizeof gc.walk);
    int action=FF_GC_MORE;
    fr=f_gc_tail(&gc.file,&gc.walk,&action);
    FRESULT end=f_close(&gc.file);
    if (fr || end) return fr ? fr : end;
    return action==FF_GC_UNLINK ? f_unlink(mark) : FR_INT_ERR;
}

/* Stop at a safe FatFs boundary; nothing in RAM is needed for reconciliation
 * next boot. On I/O failure no newly started mutation is allowed. */
static void gc_drop_item(void)
{
    if (gc.file_open) {
        (void)f_close(&gc.file);
        gc.file_open=0;
    }
    while (gc.depth) (void)f_closedir(&gc.dirs[--gc.depth]);
}
static void gc_stop(void)
{
    if (!gc.active) return;
    gc_drop_item();
    audit_end();
    gc.active=0;
    if (!tmp_native[0]) {
        (void)f_closedir(&tmp_container);
        tmp_sd_guard=0;
    }
}
static int gc_start(void)
{
    if (f_readdir(&tmp_container,NULL)!=FR_OK) return 0;
    gc.active=1; gc.removed=gc.deferred=0; gc.audited=0;
    return 1;
}
static void gc_fail(FRESULT fr)
{
    if (fr==FR_DISK_ERR || fr==FR_INT_ERR || fr==FR_NOT_READY || sd_failed) {
        klog("/tmp","cleanup stopped",fs_error(fr));
        gc_stop();
    } else {
        gc.deferred++;
        gc_drop_item();
    }
}
static int gc_append(const FILINFO *info)
{
    /* FatFs supplied the alias and the marked directory is exclusively
     * owned. Do not concatenate a path separator or special component. */
    const char *s=info->altname[0] ? info->altname : info->fname;
    if (!*s || !strcmp(s,".") || !strcmp(s,"..")) return 0;
    for (const unsigned char *t=(const unsigned char *)s;*t;t++)
        if (*t<32 || *t>126 || strchr("\\/:*?\"<>|",*t)) return 0;
    unsigned n=gc.len[gc.depth-1],m=strlen(s);
    if (n+m+2>sizeof gc.path) return 0;
    gc.path[n++]='/';
    strcpy(gc.path+n,s);
    return 1;
}
static FRESULT gc_push(DWORD parent)
{
    if (gc.depth==GC_DEPTH) return FR_DENIED;
    DIR *d=&gc.dirs[gc.depth];
    FRESULT fr=f_opendir(d,gc.path);
    if (fr) return fr;
    fr=f_gc_directory(d,parent);
    for (unsigned i=0;!fr && i<gc.depth;i++)
        if (gc.dirs[i].obj.sclust==d->obj.sclust) fr=FR_INT_ERR;
    if (fr) { (void)f_closedir(d); return fr; }
    gc.len[gc.depth++]=strlen(gc.path);
    return FR_OK;
}

/* One directory entry or one bounded file-chain batch per tick. Unusually
 * deep/giant directories, active readers and unsupported entries are
 * preserved for later inspection. Never inspect siblings such as PKG. */
static void gc_step(void)
{
    FILINFO info;
    FRESULT fr;
    if (sd_failed) { gc_stop(); return; }
    if (audit.bits) {
        int rc=audit_step();
        if (rc<0) {
            klog("/tmp","cleanup refused",rc==-EIO_ ? "FAT or ownership invalid; check offline" : errno_text(rc));
            gc_stop();
        } else if (rc) {
            audit_end();
            gc.audited=1;
            if (f_readdir(&tmp_container,NULL)!=FR_OK) gc_stop();
        }
        return;
    }
    if (gc.file_open) {
        int action=FF_GC_MORE;
        fr=f_gc_tail(&gc.file,&gc.walk,&action);
        if (!fr && action==FF_GC_TRIM) {
            fr=f_truncate(&gc.file);
            if (!fr) fr=f_sync(&gc.file);
        } else if (!fr && action==FF_GC_UNLINK) {
            fr=f_close(&gc.file);
            gc.file_open=0;
            if (!fr) fr=f_unlink(gc.path);
        }
        if (fr) gc_fail(fr);
        return;
    }
    if (!gc.depth) {
        fr=f_readdir(&tmp_container,&info);
        if (fr) { gc_fail(fr); gc_stop(); return; }
        if (!info.fname[0]) {
            if (gc.removed || gc.deferred) {
                char detail[48];
                snprintf(detail,sizeof detail,"%u removed, %u retained",gc.removed,gc.deferred);
                klog("/tmp","expired sessions",detail);
            }
            gc_stop();
            return;
        }
        if (info.fname[0]=='M' && !info.altname[0] &&
            !(info.fattrib&(AM_DIR|AM_HID|AM_SYS|AM_RDO)) && info.fsize==sizeof(struct tmp_mark)) {
            info.fname[0]='T';
            unsigned plus=tmp_index(info.fname);
            if (plus && tmp_next>=plus && tmp_next-plus>=GC_KEEP) {
                char dir[24];
                snprintf(dir,sizeof dir,"%s/T%07X",tmp_container_path,plus-1);
                if (!strcmp(info.fname,strrchr(dir,'/')+1)) {
                    fr=f_stat(dir,&info);
                    if (fr==FR_NO_FILE) {
                        if (!gc.audited) { if (!audit_begin()) gc_stop(); return; }
                        fr=gc_remove_mark(plus-1,0);
                        if (fr==FR_INVALID_OBJECT) fr=FR_OK;
                    }
                    if (fr) gc_fail(fr);
                }
            }
            return;
        }
        if (!(info.fattrib&AM_DIR) || (info.fattrib&(AM_HID|AM_SYS|AM_RDO)) ||
            info.altname[0] || info.fname[0]!='T') return;
        unsigned plus=tmp_index(info.fname);
        if (!plus || tmp_next<plus || tmp_next-plus<GC_KEEP) return;
        gc.id=plus-1;
        snprintf(gc.path,sizeof gc.path,"%s/T%07X",tmp_container_path,gc.id);
        if (strcmp(info.fname,strrchr(gc.path,'/')+1)) return;
        /* Prove ownership before inspecting the contents of a candidate. */
        fr=f_opendir(&gc.dirs[0],gc.path);
        if (fr) {gc_fail(fr);return;}
        DWORD first=gc.dirs[0].obj.sclust;
        fr=f_closedir(&gc.dirs[0]);
        if (!fr) fr=tmp_marker(gc.id,first,0);
        if (fr==FR_NO_FILE || fr==FR_INVALID_OBJECT) {gc.deferred++;return;}
        if (!fr && !gc.audited) { if (!audit_begin()) gc_stop(); return; }
        gc.first=first;
        if (!fr) fr=gc_push(tmp_container.obj.sclust);
        if (fr) gc_fail(fr);
        return;
    }
    DIR *parent=&gc.dirs[gc.depth-1];
    gc.path[gc.len[gc.depth-1]]=0;
    fr=f_readdir(parent,&info);
    if (fr) { gc_fail(fr); return; }
    if (!info.fname[0]) {
        fr=f_closedir(parent);
        gc.depth--;
        if (!fr) fr=f_unlink(gc.path);
        if (!fr && !gc.depth) {
            fr=gc_remove_mark(gc.id,gc.first); /* marker last, no unowned tree can be adopted */
            if (!fr) gc.removed++;
        }
    } else if ((info.fattrib&(AM_HID|AM_SYS|AM_RDO)) || !gc_append(&info)) {
        fr=FR_DENIED;
    } else if (info.fattrib&AM_DIR) {
        fr=gc_push(parent->obj.sclust);
    } else {
        fr=f_open(&gc.file,gc.path,FA_WRITE|FA_OPEN_EXISTING);
        if (!fr) {
            gc.file_open=1;
            memset(&gc.walk,0,sizeof gc.walk);
            for (unsigned i=0;i<gc.depth;i++)
                if (gc.dirs[i].obj.sclust==gc.file.obj.sclust) fr=FR_INT_ERR;
        }
    }
    if (fr) gc_fail(fr);
}
