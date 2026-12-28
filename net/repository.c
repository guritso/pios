#include "pios/memory.h"
#include <string.h>
#include "pios/bin.h"
#include "pios/proc.h"
#include "pios/pkg.h"
#include <stdlib.h>
#include <stdio.h>
#include "crypto/monocypher.h"
#include "pios/repo.h"
#include "pios.h"
#include "pios/storage.h"

struct source_config repo_source __attribute__((used)) = {PIOS_REPO_URL, PIOS_REPO_KEY, PIOS_REPO_MIN_SERIAL};
_Static_assert(sizeof(PIOS_REPO_URL) <= 81, "repository URL exceeds 80 bytes");

enum { INDEX_HEADER = 16, RECORD = 64, WIDE = 112, SIGNATURE = 64 };
static uint8_t *index_data;
static unsigned index_count, serial;

static unsigned le32(const uint8_t *p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | (unsigned)p[3] << 24;
}

static int padded(const uint8_t *p, unsigned size)
{
    unsigned i = 0;
    while (i < size && p[i]) i++;
    if (!i || i == size) return 0;
    while (i < size) if (p[i++]) return 0;
    return 1;
}

static unsigned stride(const uint8_t *data) { return data[7] == '2' ? WIDE : RECORD; }

static int validate(const uint8_t *data, unsigned size, int stored)
{
    if (size < INDEX_HEADER + SIGNATURE || size > REPO_MAX_INDEX ||
        (memcmp(data, "PIOSIDX1", 8) && memcmp(data, "PIOSIDX2", 8))) return -EINVAL_;
    unsigned seq = le32(data + 8), count = le32(data + 12);
    unsigned step = stride(data), extra = step - RECORD;
    if (count > size / step || size != INDEX_HEADER + count * step + SIGNATURE)
        return -EINVAL_;
    static const uint8_t zero[32];
    if (!memcmp(repo_source.key, zero, 32)) return -EACCES_;
    /* The retired key is scoped to pre-rotation snapshots on disk.
     * Never use it for network updates or other provisioned repositories. */
    static const uint8_t active[32] = PIOS_REPO_KEY;
    static const uint8_t previous[32] = PIOS_REPO_PREVIOUS_KEY;
    const uint8_t *key = repo_source.key;
    if (seq < repo_source.floor) {
        if (!stored || seq > 119 || repo_source.floor != 120 ||
            memcmp(key, active, sizeof active)) return -EACCES_;
        key = previous;
    }
    if (!seq || crypto_eddsa_check(data + size - SIGNATURE, key, data, size - SIGNATURE))
        return -EACCES_;
    for (unsigned i = 0; i < count; ++i) {
        const char *name = (const char *)data + INDEX_HEADER + step * i;
        const uint8_t *p = (const uint8_t *)name + extra;
        if (!padded((const uint8_t *)name, 13 + extra) || !bin_name_valid(name) ||
            (bin_reserved(name) && strcmp(name, "pkg")) ||
            (i && strcmp(name - step, name) >= 0) ||
            !padded(p + 13, 10) || p[23] || le32(p + 24) < 52 ||
            le32(p + 24) > BIN_MAX_BYTES || le32(p + 60)) return -EINVAL_;
        unsigned dots = 0, digits = 0;
        for (unsigned j = 13; p[j]; j++) {
            if (p[j] >= '0' && p[j] <= '9') digits++;
            else if (p[j] == '.' && digits) { dots++; digits = 0; }
            else return -EINVAL_;
        }
        if (dots != 2 || !digits) return -EINVAL_;
    }
    return 0;
}

static void activate(uint8_t *data)
{
    free(index_data);
    index_data = data;
    index_count = data ? le32(data + 12) : 0;
    serial = data ? le32(data + 8) : 0;
}

unsigned repo_serial(void) { return serial; }

unsigned repo_limit(void)
{
    /* Unsigned development peers retain their historical wire contract.
     * An SD-backed image needs a 16-byte hash per 512 bytes of file data. */
    if (!repo_enabled()) return 128 * 1024;
    unsigned arena = heap_bytes ? heap_bytes : 512 * 1024;
    return tmp_sd_path() ? arena * 32 : arena;
}

static const uint8_t *find_record(const uint8_t *data, const char *name)
{
    if (!data) return NULL;
    unsigned step = stride(data);
    for (unsigned i = 0; i < le32(data + 12); i++) {
        const uint8_t *p = data + INDEX_HEADER + i * step;
        if (!strcmp(name, (const char *)p)) return p + step - RECORD;
    }
    return NULL;
}

const uint8_t *repo_record(const char *name) { return find_record(index_data, name); }

int repo_enabled(void) { return repo_source.base[0] != 0; }
int repo_ready(void) { return index_data != NULL; }

int repo_list(const char *page, char *out)
{
    if (!index_data) return -ENODATA_;
    unsigned n = 0;
    for (; *page; page++) {
        if (*page < '0' || *page > '9' || n >= 100000 || (!n && *page == '0')) return -EINVAL_;
        n = n * 10 + *page - '0';
    }
    if (!n) n = 1;
    unsigned step = stride(index_data), per = step == WIDE ? 2 : 3;
    unsigned i = (n - 1) * per;
    char *end = out;
    for (; i < index_count && i < n * per; ++i) {
        const char *p = (const char *)index_data + INDEX_HEADER + i * step;
        end += sprintf(end, "%s%s@%s", end == out ? "" : " ", p, p + step - RECORD + 13);
    }
    if (i < index_count) sprintf(end, " next=%u", n + 1);
    if (end == out) strcpy(out, "(empty)");
    return 0;
}

int repo_url(const char *name, char *out)
{
    char base[81];
    strcpy(base, repo_source.base);
    size_t blen = strlen(base);
    while (blen > 1 && base[blen - 1] == '/')
        base[--blen] = 0;
    if (!*name) {
        sprintf(out, "GET %s/index.bin", base);
        return 0;
    }
    const uint8_t *p = repo_record(name);
    if (!p) return index_data ? -ENOENT_ : -ENODATA_;
    char *end = out + sprintf(out, "GET %s/pool/", base);
    for (unsigned j = 0; j < 32; j++) end += sprintf(end, "%02x", (unsigned)p[28+j]);
    strcpy(end, !strcmp(name,"kernel") ? ".pab" : ".elf");
    return 0;
}

unsigned repo_record_size(const uint8_t *p) { return le32(p + 24); }

int repo_matches(const uint8_t *p, unsigned size, const uint8_t *digest)
{
    return size == le32(p + 24) && !memcmp(digest, p + 28, 32);
}

const char *repo_version(const uint8_t *p)
{
    return (const char *)p + 13;
}

/* FatFs calls are serialized by the kernel. Keep sector buffers off the
 * exception stack. A file is published only after close and readback. */
static FIL store_file;
static int mounted, layout;
int repo_layout(void) { return layout; }
const char *repo_store(void) { return layout ? PKG_STORE : PKG_LEGACY; }

/* Only touched synchronously, under the same FatFs serialization as store_file. */
static DIR scan_dir;
static FILINFO scan_info;
static const char layout_magic[]="PIOSPKG2";
#define BEGIN_NAME "PIOSPKG2.BGN"
#define STAGE_NAME "PIOSPKG2.NEW"
enum { DB_PRESENT=1, DB_BEGIN=2, DB_STAGE=4 };

/* Never accept a prefix as a published record. Prefixes are meaningful
 * only for the single staging file of a positively identified transaction. */
static FRESULT check_marker(const char *path, int partial, UINT *len)
{
    uint8_t data[sizeof layout_magic-1];
    FRESULT fr=f_open(&store_file,path,FA_READ);
    if (fr) return fr;
    UINT n=0;
    FSIZE_t size=f_size(&store_file);
    if (size>sizeof data || (!partial && size!=sizeof data)) fr=FR_INVALID_OBJECT;
    else {
        fr=f_read(&store_file,data,(UINT)size,&n);
        if (!fr && (n!=size || memcmp(data,layout_magic,n))) fr=FR_INVALID_OBJECT;
    }
    FRESULT close=f_close(&store_file);
    if (len) *len=n;
    return fr ? fr : close;
}

/* Only a genuinely empty/uncreated store or our exact in-progress protocol
 * may be initialized. Unknown names, attributes, aliases, nonempty intent,
 * unexpected stage bytes and orphaned stages belong to the operator. */
static FRESULT inspect_new_store(unsigned *state, UINT *done)
{
    const char *db="1:/var/lib/pkg";
    *state=0;
    *done=0;
    FRESULT fr=f_stat(db,&scan_info);
    if (fr==FR_NO_FILE || fr==FR_NO_PATH) return FR_OK;
    if (fr) return fr;
    if (!(scan_info.fattrib&AM_DIR) || (scan_info.fattrib&(AM_RDO|AM_HID|AM_SYS)))
        return FR_DENIED;
    *state=DB_PRESENT;
    fr=f_opendir(&scan_dir,db);
    if (fr) return fr;
    while (!(fr=f_readdir(&scan_dir,&scan_info)) && *scan_info.fname) {
        if (scan_info.altname[0] || (scan_info.fattrib&(AM_RDO|AM_HID|AM_SYS|AM_DIR))) {
            fr=FR_EXIST; break;
        }
        unsigned bit=0;
        if (!strcmp(scan_info.fname,BEGIN_NAME) && !scan_info.fsize) bit=DB_BEGIN;
        if (!strcmp(scan_info.fname,STAGE_NAME) && scan_info.fsize<=sizeof layout_magic-1) bit=DB_STAGE;
        if (!bit || (*state&bit)) { fr=FR_EXIST; break; }
        *state|=bit;
    }
    FRESULT close=f_closedir(&scan_dir);
    if (fr || close) return fr ? fr : close;
    if (!(*state&DB_STAGE)) return FR_OK;
    if (!(*state&DB_BEGIN)) return FR_INVALID_OBJECT;
    return check_marker(PKG_STORE STAGE_NAME,1,done);
}

static FRESULT commit_layout(unsigned state, UINT done)
{
    /* The versioned zero-length intent never owns a cluster. A reset can
     * leave it present or absent, but cannot strand a partly written claim.
     * Retain it as provenance. Older readers only enumerate signed *.IDX. */
    FRESULT fr;
    if (!(state&DB_BEGIN)) {
        fr=f_open(&store_file,PKG_STORE BEGIN_NAME,FA_WRITE|FA_CREATE_NEW);
        if (fr) return fr;
        if ((fr=f_close(&store_file))) return fr;
    }
    UINT n=0;
    if (done<sizeof layout_magic-1) {
        fr=f_open(&store_file,PKG_STORE STAGE_NAME,FA_WRITE|
                  ((state&DB_STAGE) ? FA_OPEN_EXISTING : FA_CREATE_NEW));
        if (fr) return fr;
        if (f_size(&store_file)!=done) fr=FR_INVALID_OBJECT;
        if (!fr && done) fr=f_lseek(&store_file,done);
        UINT left=sizeof layout_magic-1-done;
        if (!fr) fr=f_write(&store_file,layout_magic+done,left,&n);
        if (!fr && n!=left) fr=FR_DENIED;
        FRESULT close=f_close(&store_file);
        if (fr || close) return fr ? fr : close;
    }
    fr=check_marker(PKG_STORE STAGE_NAME,0,NULL);
    if (fr) return fr;
    /* Same-directory, no-replace publication, never a rename out of /tmp.
     * FatFs is not journaled. If power loss duplicates a name, nothing
     * automatically unlinks the possibly shared cluster from this DB. */
    fr=f_rename(PKG_STORE STAGE_NAME,PKG_STORE "V2.READY");
    return fr ? fr : check_marker(PKG_STORE "V2.READY",0,NULL);
}

static FRESULT prepare_layout(void)
{
    static const char *const dirs[] = {
        "1:/usr", "1:/usr/bin", "1:/usr/lib", "1:/usr/share",
        "1:/var", "1:/var/lib", "1:/var/cache", "1:/var/cache/pkg",
        "1:/var/log", "1:/boot", "1:/home", "1:/mnt"
    };
    layout=0;
    FRESULT fr=f_stat(PKG_STORE "V2.READY",&scan_info);
    if (!fr) {
        if (scan_info.fattrib&AM_DIR) return FR_INVALID_OBJECT;
        fr=check_marker(PKG_STORE "V2.READY",0,NULL);
        if (fr) return fr;
        /* On FAT a torn rename can leave two names pointing at one data
         * cluster. Never let pkg write that database or unlink either name.
         * The versioned BGN scopes this rule to our bootstrap protocol. */
        fr=f_stat(PKG_STORE STAGE_NAME,&scan_info);
        if (!fr) {
            fr=f_stat(PKG_STORE BEGIN_NAME,&scan_info);
            if (!fr) return FR_INVALID_OBJECT;
        }
        if (fr!=FR_NO_FILE && fr!=FR_NO_PATH) return fr;
        layout=1;
        return FR_OK;
    }
    if (fr!=FR_NO_FILE && fr!=FR_NO_PATH) return fr;
    fr=f_stat("1:/PIOS-TMP/PKG",&scan_info);
    if (!fr) return (scan_info.fattrib&AM_DIR) ? FR_OK : FR_INVALID_OBJECT;
    if (fr!=FR_NO_PATH && fr!=FR_NO_FILE) return fr;
    unsigned state;
    UINT done;
    fr=inspect_new_store(&state,&done);
    if (fr) return fr;
    if (!tmp_sd_path()) return FR_NOT_READY;
    if (sd_health("pkg")) return FR_DISK_ERR;
    for (unsigned i=0;i<sizeof dirs/sizeof *dirs;i++) {
        fr=f_mkdir(dirs[i]);
        if (fr==FR_EXIST && !f_stat(dirs[i],&scan_info) && (scan_info.fattrib&AM_DIR)) continue;
        if (fr) return fr;
    }
    if (!(state&DB_PRESENT) && (fr=f_mkdir("1:/var/lib/pkg"))) return fr;
    fr=commit_layout(state,done);
    if (!fr) layout=1;
    return fr;
}

int store_load(const char *path, uint8_t **data, unsigned *size)
{
    FRESULT fr = f_open(&store_file, path, FA_READ);
    if (fr) return fs_errno(fr);
    unsigned len = f_size(&store_file);
    uint8_t *buf = len && len <= heap_bytes ? kmalloc(MEM_PKG, len) : NULL;
    UINT n = 0;
    if (buf) fr = f_read(&store_file, buf, len, &n);
    FRESULT close = f_close(&store_file);
    if (!buf) return len ? -ENOMEM_ : -EINVAL_;
    if (fr || close || n != len) { free(buf); return -EIO_; }
    *data = buf;
    *size = len;
    return 0;
}

int store_write(const char *path, const void *data, unsigned size)
{
    FRESULT fr = f_open(&store_file, path, FA_WRITE | FA_CREATE_ALWAYS);
    if (fr) return fs_errno(fr);
    UINT n = 0;
    fr = f_write(&store_file, data, size, &n);
    FRESULT close = f_close(&store_file);
    if (fr || close) return fs_errno(fr ? fr : close);
    if (n != size) return -ENOSPC_;
    uint8_t *check;
    unsigned len;
    int rc = store_load(path, &check, &len);
    if (rc) return rc;
    if (len != size || memcmp(check, data, size)) rc = -EIO_;
    free(check);
    return rc;
}

static void index_path(char *path, unsigned id)
{
    sprintf(path, "%s%08X.IDX", repo_store(), id);
}

int repo_accept_index(uint8_t *data, unsigned size)
{
    int rc = validate(data, size, 0);
    if (rc) return rc;
    if (tmp_sd_path() && !mounted && !index_data)
        repo_restore();
    unsigned seq = le32(data + 8);
    if (seq < serial || (seq == serial &&
        (stride(data) != stride(index_data) || index_count != le32(data + 12) ||
         memcmp(index_data, data, size)))) return -EACCES_;
    if (tmp_sd_path() && seq != serial) {
        if (!mounted) return -EIO_;
        char path[40];
        index_path(path, seq);
        const char *temp = layout ? PKG_STORE "INDEX.NEW" : PKG_LEGACY "INDEX.NEW";
        rc = store_write(temp, data, size);
        if (rc) return rc;
        FRESULT fr = f_rename(temp, path);
        if (fr) return fs_errno(fr);
    }
    activate(data);
    return 0;
}

void repo_detach(void)
{
    mounted = 0;
    activate(NULL);
}

static int read_index(unsigned id, uint8_t **out)
{
    char path[40];
    index_path(path, id);
    unsigned size;
    int rc = store_load(path, out, &size);
    if (rc) return rc;
    rc = validate(*out, size, 1);
    if (rc || le32(*out + 8) != id) {
        free(*out);
        return rc ? rc : -EINVAL_;
    }
    return 0;
}

/* Only shared during synchronous registry restore. Never retain a second
 * catalog while the user session is running. */
static uint8_t *restore_index;

void repo_restore(void)
{
    repo_detach();
    FRESULT fr = prepare_layout();
    if (!fr) fr=f_opendir(&scan_dir,layout?"1:/var/lib/pkg":"1:/PIOS-TMP/PKG");
    if (fr) { klog("pkg", "store", fs_error(fr)); return; }
    unsigned best = 0;
    while (!(fr = f_readdir(&scan_dir, &scan_info)) && scan_info.fname[0]) {
        if (strlen(scan_info.fname) != 12 || strcmp(scan_info.fname + 8, ".IDX")) continue;
        unsigned seq = 0;
        for (unsigned i = 0; i < 8; ++i) {
            char c = scan_info.fname[i];
            if (c >= '0' && c <= '9') c -= '0';
            else if (c >= 'A' && c <= 'F') c -= 'A' - 10;
            else { seq = 0; break; }
            seq = seq * 16 + c;
        }
        if (seq > best) best = seq;
    }
    FRESULT close = f_closedir(&scan_dir);
    if (fr || close) { klog("pkg", "scan", "EIO"); return; }
    mounted = 1;
    if (!best) { bin_restore(); return; }
    uint8_t *data;
    int rc = read_index(best, &data);
    if (!rc) activate(data);
    klog("pkg", "index", errno_text(rc));
    bin_restore();
    free(restore_index);
    restore_index = NULL;
}

/* An installed version can predate the current catalog. Authenticate its
 * original snapshot and recover the file digest from that signed record. */
int repo_proof(unsigned id, const char *name, unsigned *size, uint8_t digest[32], char *version)
{
    uint8_t *data = index_data;
    if (!id || id > serial) return -EACCES_;
    if (id != serial) {
        if (!restore_index || le32(restore_index + 8) != id) {
            free(restore_index);
            restore_index = NULL;
            int rc = read_index(id, &data);
            if (rc) return rc;
            restore_index = data;
        }
        data = restore_index;
    }
    const uint8_t *p = find_record(data, name);
    if (p) {
        *size = le32(p + 24);
        memcpy(digest, p + 28, 32);
        strcpy(version, repo_version(p));
    }
    return p ? 0 : -ENOENT_;
}
