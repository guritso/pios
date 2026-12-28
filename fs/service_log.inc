/* Managed service logs. Included by fd.c to keep the implementation
 * with its shared open-file description, not individual fd numbers.
 * FatFs has no atomic replace. Never delete the active file: stage the
 * incoming bytes first, then expire only the owned previous generation. */
enum { SERVICE_LOG_CAP = 32 * 1024 };
#define LOG_SUFFIX ".archive"
#define LOG_OWNER "/owner"
#define LOG_PREV "/previous.log"
#define LOG_NEXT "/next.log"
#define LOG_EXPIRED "/expired.log"
static const char log_owner[]="PiOS service log archive v1\n";
/* One FAT sector/metadata workspace, reused sequentially. This is safe
 * because all filesystem operations execute on the serialized kernel lane.
 * No live handle survives the helper returning. */
static FIL log_file;
static FILINFO log_info;

static int log_result(FRESULT fr)
{
    /* A file held open by another reader may refuse rotation. Never
     * sleep indefinitely in SYS_WRITE waiting for an unrelated fd. */
    return fr==FR_LOCKED||fr==FR_TIMEOUT ? -EBUSY_ : map_fr(fr);
}
#ifdef PIOS_PAN
static int log_path_valid(const char *rooted)
{
    static const char prefix[]="/var/log/";
    if(strncmp(rooted,prefix,sizeof prefix-1))return 0;
    const char *leaf=rooted+sizeof prefix-1;
    unsigned n=strlen(leaf);
    if(n<=4 || strcmp(leaf+n-4,".log"))return 0;
    n -= n>10 && !strcmp(leaf+n-10,".stdio.log") ? 10 : 4;
    if(n>=PROC_NAME)return 0;
    char service[PROC_NAME];
    memcpy(service,leaf,n);service[n]=0;
    return service_name_valid(service);
}
#endif
static void log_child(char *dst,const char *path,const char *child)
{
    strcpy(dst,path);strcat(dst,LOG_SUFFIX);strcat(dst,child);
}
/* No user-controlled path of arbitrary length reaches these helpers. */
static int log_stat(const char *name,FILINFO *st)
{
    FRESULT fr=f_stat(name,st);
    if(fr==FR_NO_FILE||fr==FR_NO_PATH)return 0;
    return fr?log_result(fr):1;
}
__attribute__((noinline)) static int log_archive(const char *path,int create)
{
    char dir[80],mark[80];
    /* FAT operations are serialized by the kernel. Keep the sector buffer
     * off the 4 KiB per-process SVC stack. */
    FILINFO *st=&log_info;
    FIL *file=&log_file;
    log_child(dir,path,"");
    log_child(mark,path,LOG_OWNER);
    int found=log_stat(dir,st);
    if(found<0)return found;
    if(!found){
        if(!create)return 0;
        FRESULT fr=f_mkdir(dir);
        if(fr)return log_result(fr);
        /* Only an exclusively created directory grants ownership.
         * A partial marker after power loss is not accepted. */
        fr=f_open(file,mark,FA_WRITE|FA_CREATE_NEW);
        if(fr)return log_result(fr);
        UINT n=0;
        fr=f_write(file,log_owner,sizeof log_owner-1,&n);
        FRESULT end=f_close(file);
        if(end)(void)f_abandon(file);
        if(fr||end)return log_result(fr?fr:end);
        if(n!=sizeof log_owner-1)return -ENOSPC_;
    }else if(!(st->fattrib&AM_DIR))return -EEXIST_;
    char check[sizeof log_owner];
    FRESULT fr=f_open(file,mark,FA_READ|FA_OPEN_EXISTING);
    if(fr)return fr==FR_NO_FILE?-EEXIST_:log_result(fr);
    UINT n=0;fr=f_read(file,check,sizeof check,&n);
    FRESULT end=f_close(file);
    if(end)(void)f_abandon(file);
    if(fr||end)return log_result(fr?fr:end);
    if(n!=sizeof log_owner-1||memcmp(check,log_owner,n))return -EEXIST_;
    return 1;
}
__attribute__((noinline)) static int log_regular(const char *path)
{
    int rc=log_stat(path,&log_info);
    if(rc==1 && (log_info.fattrib&AM_DIR))return -EISDIR_;
    return rc;
}
/* Recovery recognizes only the states of the same-directory transaction.
 * Before promotion, the old previous is parked instead of unlinked. A
 * failed/unacknowledged write keeps the prior active AND previous generation.
 * A power loss after promotion leaves an owned expired generation to reap.
 * Contradictory states and unknown files/markers fail closed. */
__attribute__((noinline)) static int log_recover(const char *path)
{
    int rc=log_archive(path,0);
    if(rc<=0)return rc;
    char next[80],prev[80],expired[80];
    log_child(next,path,LOG_NEXT);log_child(prev,path,LOG_PREV);
    log_child(expired,path,LOG_EXPIRED);
    int staged=log_regular(next), previous=log_regular(prev),
        old=log_regular(expired), active=log_regular(path);
    if(staged<0||previous<0||old<0||active<0)return -EIO_;
    if(active){
        if(old && !previous){
            /* Interrupted before moving active: restore original previous. */
            if(!staged)return -EIO_;
            FRESULT fr=f_rename(expired,prev);
            if(fr)return log_result(fr);
        }else if(old){
            /* Completed promotion (next no longer exists). */
            if(staged)return -EIO_;
            return log_result(f_unlink(expired));
        }
        if(staged)return log_result(f_unlink(next));
        return 0;
    }
    if(staged && previous){
        FRESULT fr=f_rename(next,path);
        if(fr)return log_result(fr);
        if(old)(void)f_unlink(expired);
        return 0;
    }
    return old||staged?-EIO_:0;
}
static int log_open_active(struct kfile *slot)
{
    int exists=log_regular(slot->log_path);
    if(exists<0)return exists;
    int rc=log_recover(slot->log_path);
    if(rc<0 && !exists)return rc;
    /* A colliding archive must not stop logging into an existing active
     * file below the cap. Rotation will fail closed until it is resolved. */
    FRESULT fr=f_open(&slot->fil,slot->log_path,FA_WRITE|FA_OPEN_ALWAYS);
    if(fr)return log_result(fr);
    slot->log_closed=0;
    return 0;
}
__attribute__((noinline)) static long log_rotate(struct kfile *slot,const void *buf,unsigned len)
{
    if(copy_busy())return -EBUSY_;
    const char *path=slot->log_path;
    int rc=log_archive(path,1);
    if(rc<0)return rc;
    rc=log_recover(path);
    if(rc<0)return rc;
    char next[80],prev[80],expired[80];
    FILINFO *st=&log_info;
    FIL *stage=&log_file;
    log_child(next,path,LOG_NEXT);log_child(prev,path,LOG_PREV);
    log_child(expired,path,LOG_EXPIRED);
    int previous=log_regular(prev);
    if(previous<0)return previous;
    FRESULT fr=f_sync(&slot->fil);
    if(fr)return log_result(fr);
    /* A directory handle does not pin every ancestor. Refuse to rotate
     * a name whose directory entry no longer belongs to this open file. */
    fr=f_stat(path,st);
    if(fr)return log_result(fr);
    if(st->entry_id!=slot->stat.ino || st->fsize!=f_size(&slot->fil))
        return -EBUSY_;
    fr=f_open(stage,next,FA_WRITE|FA_CREATE_NEW);
    if(fr)return log_result(fr);
    UINT n=0;
    fr=f_write(stage,buf,len,&n);
    FRESULT end=f_close(stage);
    if(end)(void)f_abandon(stage);
    if(fr||end||n!=len){
        if(!end)(void)f_unlink(next);
        return fr||end?log_result(fr?fr:end):-ENOSPC_;
    }
    fr=f_stat(next,st);
    if(fr||st->fsize!=len)return fr?log_result(fr):-EIO_;
    fr=f_close(&slot->fil);
    if(fr)return log_result(fr);
    slot->log_closed=1;
    /* Keep both old generations until a verified staged write is published.
     * Every rename refuses replacement; the owned expired file is removed
     * only after successful promotion, by recovery as well as normal writes. */
    if(previous){
        fr=f_rename(prev,expired);
        if(fr)goto recover;
    }
    fr=f_rename(path,prev);
    if(fr)goto recover;
    fr=f_rename(next,path);
    if(fr)goto recover;
    if(previous)(void)f_unlink(expired);
    (void)log_open_active(slot); /* already committed even if reopen fails */
    if(!slot->log_closed && !f_stat(path,st))slot->stat.ino=st->entry_id;
    return len;
recover:
    rc=log_result(fr);
    /* If the first rename succeeded, prior active is still in previous.
     * A later open retries publishing the owned stage, otherwise fails
     * closed without overwriting either generation. */
    if(!log_open_active(slot) && !f_stat(path,st))slot->stat.ino=st->entry_id;
    return rc;
}
__attribute__((noinline)) static long log_write(struct kfile *slot,const void *buf,unsigned len)
{
    if(!len)return 0;
    if(slot->log_closed){
        if(copy_busy())return -EBUSY_;
        int rc=log_open_active(slot);
        if(rc<0)return rc;
        if(!f_stat(slot->log_path,&log_info))slot->stat.ino=log_info.entry_id;
    }
    FSIZE_t size=f_size(&slot->fil);
    if(size>=SERVICE_LOG_CAP){
        if(len>SERVICE_LOG_CAP)len=SERVICE_LOG_CAP;
        return log_rotate(slot,buf,len);
    }
    if(len>SERVICE_LOG_CAP-size)len=(unsigned)(SERVICE_LOG_CAP-size);
    FRESULT fr=f_lseek(&slot->fil,size);
    if(fr)return log_result(fr);
    UINT n=0;fr=f_write(&slot->fil,buf,len,&n);
    return fr?log_result(fr):n?(long)n:-ENOSPC_;
}
