/* Read-only /bin: a resident shell and authenticated package images.
 * An open descriptor keeps its original generation until the last close. */
#include "pios/memory.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pios/bin.h"
#include "pios/pkg.h"
#include "pios/pkg_version.h"
#include "pios.h"
#include "pios/proc.h"
#include "pios/storage.h"
#include "crypto/monocypher.h"

extern const unsigned char sh_elf[];
extern const unsigned sh_elf_len;
extern const unsigned char apps_elf[];
extern const unsigned apps_elf_len;
static struct bin_image shell_image, applet_image;
static struct bin_image *pkg_override;
static const char *const system_names[] = {
    "sh",
#define APP(name) #name,
#include "pios/applets.def"
#undef APP
};
enum { SYSTEM_COUNT = sizeof system_names / sizeof *system_names };

static int system_index(const char *name)
{
    for (unsigned i = 0; i < SYSTEM_COUNT; ++i)
        if (!strcmp(name, system_names[i]))
            return (int)i;
    return -1;
}
int bin_reserved(const char *name)
{
    return system_index(name) >= 0 || !strcmp(name, "export") ||
           !strcmp(name, "unset") || !strcmp(name, "cd") || !strcmp(name, "exit") ||
           !strcmp(name, "help") || !strcmp(name, "run");
}
struct binding {
    char name[BIN_NAME + 1];
    struct bin_image *image;
};
static struct binding *installed;
static unsigned capacity;
static int commit_bindings(void);
static int restoring;

int bin_path(const char *p)
{
    return !strncmp(p, "/bin", 4) && (!p[4] || p[4] == '/');
}
int bin_name_valid(const char *p)
{
    if (!p || *p < 'a' || *p > 'z' || strlen(p) > BIN_NAME)
        return 0;
    for (; *p; ++p)
        if (!(*p >= 'a' && *p <= 'z') && !(*p >= '0' && *p <= '9') && *p != '-')
            return 0;
    return 1;
}
#ifdef PIOS_NOR_BOOT
static int package_only(const char *name)
{
    return !strcmp(name,"head") || !strcmp(name,"tail");
}
#endif

static struct bin_image *coreutils_image(void)
{
    for (unsigned i=0;i<capacity;i++)
        if (installed[i].image && !strcmp(installed[i].name,"coreutils"))
            return installed[i].image;
    return NULL;
}

const char *bin_name(unsigned pos)
{
#ifdef PIOS_NOR_BOOT
    if (!coreutils_image()) {
        for (unsigned i=0;i<SYSTEM_COUNT;i++) {
            if (package_only(system_names[i])) continue;
            if (!pos) return system_names[i];
            pos--;
        }
    } else
#endif
    {
        if (pos < SYSTEM_COUNT)
            return system_names[pos];
        pos -= SYSTEM_COUNT;
    }
    for (unsigned i = 0; i < capacity; i++) {
        if (!installed[i].image)
            continue;
        if (!pos)
            return installed[i].name;
        --pos;
    }
    return NULL;
}
unsigned bin_inode(const char *path)
{
    if (strncmp(path,"/bin/",5)) return 0;
    int system=system_index(path+5);
#ifdef PIOS_NOR_BOOT
    if (package_only(path+5) && !coreutils_image()) return 0;
#endif
    if (system>=0)return (unsigned)system+1;
    for(unsigned i=0;i<capacity;i++)
        if(installed[i].image&&!strcmp(path+5,installed[i].name))return SYSTEM_COUNT+i+1;
    return 0;
}
struct bin_image *bin_lookup(const char *path)
{
    if (strncmp(path, "/bin/", 5))
        return NULL;
    const char *n = path + 5;
    int system = system_index(n);
    if (pkg_override && !strcmp(n, "pkg"))
        return pkg_override;
    if (!system) {
        shell_image.data = sh_elf;
        shell_image.size = sh_elf_len;
        return &shell_image;
    }
    if (system > 0) {
        /* A signed package can override utilities but never recovery controls. */
        static const char *const utilities[] = {
#define UTILITY(name) #name,
#include "pios/coreutils.def"
#undef UTILITY
        };
        for (unsigned i=0; i<sizeof utilities/sizeof *utilities; ++i)
            if (!strcmp(n,utilities[i])) {
                struct bin_image *image=coreutils_image();
                if (image) return image;
                break;
            }
#ifdef PIOS_NOR_BOOT
        if (package_only(n)) return NULL;
#endif
        applet_image.data = apps_elf;
        applet_image.size = apps_elf_len;
        return &applet_image;
    }
    for (unsigned i = 0; i < capacity; i++)
        if (installed[i].image && !strcmp(n, installed[i].name))
            return installed[i].image;
    return NULL;
}
/* A session directory is never reused; names are created exclusively and
 * never imported from the card. A verified file retains only block digests
 * in RAM, so swapping or editing media cannot replace validated ELF bytes. */
enum { BIN_BLOCK = 512, BIN_DIGEST = 16 };
static struct bin_image *staging;
static FIL stage_file, read_file;
static uint8_t disk_block[BIN_BLOCK];
static unsigned sequence, disk_images;
static int detaching;

static int disk_current(const struct bin_image *p)
{
    const char *base = tmp_sd_path();
    return base && (p->object_id || (!strncmp(p->disk_path, base, strlen(base)) &&
           p->disk_path[strlen(base)] == '/'));
}

int bin_alloc(unsigned size, struct bin_image **out)
{
    if (size < 52 || size > repo_limit())
        return -EINVAL_;
    const char *base = tmp_sd_path();
    unsigned bytes = base ? 0 : size;
    struct bin_image *p = kmalloc(MEM_PKG, sizeof *p + bytes);
    if (!p)
        return -ENOMEM_;
    memset(p, 0, sizeof *p);
    p->size = size;
    p->refs = 1;
    if (base) {
        /* 8.3 name, unique across overlapping generations. */
        if (staging || sequence == 0x0fffffff || strlen(base) + 10 > sizeof p->disk_path) {
            free(p);
            return staging ? -EBUSY_ : -ENOSPC_;
        }
        sprintf(p->disk_path, "%s/P%07X", base, ++sequence);
        FRESULT fr = f_open(&stage_file, p->disk_path, FA_WRITE | FA_CREATE_NEW);
        if (fr) {
            free(p);
            return fr == FR_DENIED ? -ENOSPC_ : fs_errno(fr);
        }
        ++disk_images;
        staging = p;
    } else {
        p->data = (uint8_t *)(p + 1);
    }
    *out = p;
    return 0;
}

int bin_write(struct bin_image *p, unsigned offset, const void *data, unsigned length)
{
    if (offset > p->size || length > p->size - offset || p->verified)
        return -EINVAL_;
    if (p->data) {
        memcpy((uint8_t *)(p + 1) + offset, data, length);
        return 0;
    }
    if (staging != p || !disk_current(p) || f_tell(&stage_file) != offset)
        return -EIO_;
    UINT n = 0;
    FRESULT fr = f_write(&stage_file, data, length, &n);
    return fr ? fs_errno(fr) : n == length ? 0 : -ENOSPC_;
}

static int disk_open(struct bin_image *p)
{
    if (!disk_current(p))
        return -EIO_;
    FRESULT fr = f_open(&read_file, p->disk_path, FA_READ);
    if (fr)
        return fs_errno(fr);
    if (f_size(&read_file) != p->size) {
        (void)f_close(&read_file);
        return -EIO_;
    }
    return 0;
}

static int disk_read(unsigned off, unsigned length)
{
    FRESULT fr = f_lseek(&read_file, off);
    UINT n = 0;
    if (!fr)
        fr = f_read(&read_file, disk_block, length, &n);
    return fr ? fs_errno(fr) : n == length ? 0 : -EIO_;
}

/* Read only bounded x.y.z metadata. Older binaries have no version record. */
static void read_version(struct bin_image *p, const uint8_t *data, unsigned n)
{
    for (unsigned i = 0; !p->version[0] && i + 16 <= n; i += 16) {
        if (memcmp(data + i, "PIOSV:", 6) || data[i + 15])
            continue;
        const char *v = (const char *)data + i + 6;
        unsigned dots = 0, digits = 0;
        for (unsigned j = 0; v[j]; j++) {
            if (v[j] >= '0' && v[j] <= '9') {
                digits++;
            } else if (v[j] == '.' && digits) {
                digits = 0;
                dots++;
            } else {
                digits = 0;
                break;
            }
        }
        if (digits && dots == 2)
            strcpy(p->version, v);
    }
}

int bin_verify(struct bin_image *p, const uint8_t expected[32])
{
    uint8_t hash[32];
    if (p->data) {
        read_version(p, p->data, p->size);
        crypto_blake2b(hash, sizeof hash, p->data, p->size);
    } else {
        FRESULT fr;
        if (!p->persistent) {
            if (staging != p || !disk_current(p) || f_tell(&stage_file) != p->size)
                return -EIO_;
            fr = f_close(&stage_file);
            if (fr) return fs_errno(fr);
            staging = NULL;
        }
        if (!p->blocks) {
            p->blocks = kmalloc(MEM_PKG, ((p->size + BIN_BLOCK - 1) / BIN_BLOCK) * BIN_DIGEST);
            if (!p->blocks) return -ENOMEM_;
        }
        int rc = disk_open(p);
        if (rc)
            return rc;
        crypto_blake2b_ctx ctx;
        crypto_blake2b_init(&ctx, sizeof hash);
        for (unsigned off = 0; off < p->size; off += BIN_BLOCK) {
            unsigned n = p->size - off;
            if (n > BIN_BLOCK) n = BIN_BLOCK;
            rc = disk_read(off, n);
            if (rc) break;
            read_version(p, disk_block, n);
            crypto_blake2b_update(&ctx, disk_block, n);
            crypto_blake2b(p->blocks + off / BIN_BLOCK * BIN_DIGEST,
                           BIN_DIGEST, disk_block, n);
        }
        fr = f_close(&read_file);
        if (rc || fr)
            return rc ? rc : fs_errno(fr);
        crypto_blake2b_final(&ctx, hash);
    }
    if (crypto_verify32(expected, hash))
        return -EIO_;
    memcpy(p->digest, hash, sizeof hash);
    p->verified = 1;
    return 0;
}

int bin_read(struct bin_image *p, unsigned offset, void *data, unsigned length)
{
    if (offset > p->size || length > p->size - offset)
        return -EINVAL_;
    if (!length)
        return 0;
    if (p->data) {
        memcpy(data, p->data + offset, length);
        return 0;
    }
    if (!p->verified) {
        if (!p->persistent) return -EIO_;
        int error = bin_verify(p, p->digest);
        if (error) {
            klog("pkg", "verify", errno_text(error));
            free(p->blocks);
            p->blocks = NULL;
            return error;
        }
    }
    int rc = disk_open(p);
    if (rc)
        return rc;
    uint8_t *dst = data;
    while (length) {
        unsigned base = offset / BIN_BLOCK * BIN_BLOCK;
        unsigned intra = offset - base, n = p->size - base;
        if (n > BIN_BLOCK) n = BIN_BLOCK;
        rc = disk_read(base, n);
        if (rc) break;
        uint8_t digest[BIN_DIGEST];
        crypto_blake2b(digest, sizeof digest, disk_block, n);
        if (crypto_verify16(digest, p->blocks + base / BIN_BLOCK * BIN_DIGEST)) {
            rc = -EIO_;
            break;
        }
        unsigned chunk = n - intra;
        if (chunk > length) chunk = length;
        memcpy(dst, disk_block + intra, chunk);
        dst += chunk;
        offset += chunk;
        length -= chunk;
    }
    FRESULT fr = f_close(&read_file);
    return rc ? rc : fs_errno(fr);
}

void bin_hold(struct bin_image *p)
{
    if (p && p != &shell_image && p != &applet_image)
        p->refs++;
}
void bin_release(struct bin_image *p)
{
    if (!p || p == &shell_image || p == &applet_image || --p->refs)
        return;
    if (p->disk_path[0]) {
        if (staging == p) {
            (void)f_close(&stage_file);
            staging = NULL;
        }
        if (!detaching && !p->persistent && disk_current(p))
            (void)f_unlink(p->disk_path);
        free(p->blocks);
        --disk_images;
    }
    free(p);
}

/* Called before tearing down the /tmp session. Existing RAM generations
 * survive; verified SD generations can only be used within this session. */
int bin_tmp_detach(void)
{
    if (staging)
        return 1;
    unsigned published = 0;
    if (pkg_override && pkg_override->disk_path[0]) {
        if (pkg_override->refs != 1)
            return 1;
        ++published;
    }
    for (unsigned i = 0; i < capacity; ++i) {
        struct bin_image *p = installed[i].image;
        if (p && p->disk_path[0]) {
            if (p->refs != 1)
                return 1;
            ++published;
        }
    }
    if (disk_images != published) /* Older generations still have a reader. */
        return 1;
    detaching = 1;
    if (pkg_override && pkg_override->disk_path[0]) {
        bin_release(pkg_override);
        pkg_override = NULL;
    }
    for (unsigned i = 0; i < capacity; ++i) {
        struct bin_image *p = installed[i].image;
        if (p && p->disk_path[0]) {
            installed[i].image = NULL;
            bin_release(p);
        }
    }
    detaching = 0;
    return 0;
}

static int bin_slot(const char *name, int update)
{
    if (!bin_name_valid(name))
        return -EINVAL_;
    if (bin_reserved(name))
        return -EROFS_;
    int empty = -1;
    for (unsigned i = 0; i < capacity; i++) {
        if (installed[i].image && !strcmp(installed[i].name, name))
            return update ? i : -EEXIST_;
        if (!installed[i].image && empty < 0)
            empty = i;
    }
    if (update) return -ENOENT_;
    return empty < 0 ? (int)capacity : empty;
}
int bin_can_publish(const char *name, int update)
{
    if (name && !strcmp(name, "pkg"))
        return update ? 0 : -EEXIST_;
    int slot = bin_slot(name, update);
    return slot < 0 ? slot : 0;
}
/* Move a live generation away from its public FAT name before changing
 * the registry. Existing process references follow the same bin_image.
 * A reboot between renames resolves the committed object by ID first. */
static int retire(struct bin_image *p)
{
    if (!p || !p->persistent || !repo_layout()) return 0;
    char dest[40];
    sprintf(dest, PKG_STORE "%08X.ELF",p->object_id);
    if (!strcmp(dest,p->disk_path)) return 0;
    FRESULT fr=f_rename(p->disk_path,dest);
    if (fr) return fs_errno(fr);
    strcpy(p->disk_path,dest);
    return 0;
}

static void publish_name(struct bin_image *p,const char *name)
{
    if (!repo_layout() || !p || !p->persistent) return;
    char dest[sizeof p->disk_path];
    sprintf(dest,PKG_BIN "%s",name);
    if (!strcmp(dest,p->disk_path)) return;
    FRESULT fr=f_rename(p->disk_path,dest);
    if (!fr) strcpy(p->disk_path,dest);
    else klog("pkg","retain object by id",fs_error(fr));
}

int bin_publish(const char *name, int update, struct bin_image *p)
{
    if (!p || (!p->verified && !restoring))
        return -EINVAL_;
    struct bin_image **slot;
    if (name && !strcmp(name, "pkg")) {
        if (!update) return -EEXIST_;
        slot = &pkg_override;
    } else {
        int i = bin_slot(name, update);
        if (i < 0) return i;
        if ((unsigned)i == capacity) {
            unsigned next = capacity + 8;
            struct binding *grown = kmalloc(MEM_PKG, sizeof *grown * next);
            if (!grown) return -ENOMEM_;
            if (capacity) memcpy(grown, installed, capacity * sizeof *grown);
            memset(grown + capacity, 0, (next - capacity) * sizeof *grown);
            free(installed);
            installed = grown;
            capacity = next;
        }
        strcpy(installed[i].name, name);
        slot = &installed[i].image;
    }
    struct bin_image *old = *slot;
    if (!restoring && repo_enabled() && p->disk_path[0]) {
        char dest[sizeof p->disk_path];
        FRESULT fr;
        do {
            if (sequence == 0x0fffffff) return -ENOSPC_;
            sprintf(dest, "%s%08X.ELF", repo_store(), ++sequence);
            if (old && old->object_id==sequence) { fr=FR_EXIST; continue; }
            fr = f_rename(p->disk_path, dest);
        } while (fr == FR_EXIST);
        if (fr) return fs_errno(fr);
        strcpy(p->disk_path, dest);
        p->object_id = sequence;
        p->source_serial = repo_serial();
        int rc=retire(old);
        if (rc) return rc;
        *slot = p;
        rc = commit_bindings();
        if (rc) { *slot = old; publish_name(old,name); return rc; }
        p->persistent = 1;
        publish_name(p,name);
    }
    bin_hold(p);
    *slot = p;
    if (old && old != p) old->persistent = 0;
    bin_release(old);
    return 0;
}

int bin_manage(unsigned op, const char *name, char *out)
{
    unsigned skip = 0;
    if (!op && *name == '+') {
        for (++name; *name; name++) {
            if (*name < '0' || *name > '9' || skip > 99999) return -EINVAL_;
            skip = 10 * skip + *name - '0';
        }
    }
    if (op > 1 || ((op || *name) && !bin_name_valid(name)))
        return -EINVAL_;
    if (*name && bin_reserved(name) && strcmp(name, "pkg"))
        return op ? -EROFS_ : -ENOENT_;
    unsigned seen = 0;
    char *end = out;
    for (unsigned i = 0; i <= capacity; i++) {
        const char *n = i ? installed[i - 1].name : "pkg";
        struct bin_image **slot = i ? &installed[i - 1].image : &pkg_override;
        struct bin_image *image = *slot;
        if ((i && !image) || (*name && strcmp(name, n)))
            continue;
        if (op) {
            if (!image)
                return -EROFS_;
            int retired=retire(image);
            if (retired) return retired;
            *slot = NULL;
            if (image->persistent) {
                int rc = commit_bindings();
                if (rc) { *slot = image; publish_name(image,n); return rc; }
                image->persistent = 0;
            }
            bin_release(image);
            sprintf(out, "removed %s", n);
            return 0;
        }
        if (seen++ < skip) continue;
        if ((unsigned)(end - out) + strlen(n) + 30 >= MSG) {
            sprintf(end, "\nnext=+%u", seen - 1);
            break;
        }
        const char *version = image ? image->version : PIOS_PKG_VERSION;
        end += sprintf(end, "%s%s %s", end == out ? "" : "\n", n, *version ? version : "unknown");
    }
    return end == out ? -ENOENT_ : 0;
}

/* Two alternating manifests. The checksum detects torn writes. Trust for
 * executable bytes comes exclusively from the signed catalog and ELF loader. */
struct receipt {
    uint32_t object, serial;
    char name[BIN_NAME + 1];
    uint8_t reserved[3];
};
struct registry {
    uint32_t magic, generation, count;
    struct receipt rows[];
};
enum { REG_MAGIC = 0x31474b50, CHECK_BYTES = 32 };
static unsigned generation;
static int registry_failed;

static const char *registry_path(unsigned g)
{
    if (!repo_layout()) return g & 1 ? PKG_LEGACY "STATE1.DB" : PKG_LEGACY "STATE0.DB";
    return g & 1 ? PKG_STORE "STATE1.DB" : PKG_STORE "STATE0.DB";
}

static int commit_bindings(void)
{
    if (registry_failed || generation == UINT32_MAX) return -EIO_;
    unsigned bytes = sizeof(struct registry) + (capacity + 1) * sizeof(struct receipt);
    struct registry *r = kmalloc(MEM_PKG, bytes + CHECK_BYTES);
    if (!r) return -ENOMEM_;
    memset(r, 0, bytes);
    r->magic = REG_MAGIC;
    r->generation = generation + 1;
    for (unsigned i = 0; i <= capacity; i++) {
        struct bin_image *p = i ? installed[i-1].image : pkg_override;
        if (!p || !p->object_id) continue;
        struct receipt *row = &r->rows[r->count++];
        row->object = p->object_id;
        row->serial = p->source_serial;
        strcpy(row->name, i ? installed[i-1].name : "pkg");
    }
    bytes = sizeof *r + r->count * sizeof(struct receipt);
    crypto_blake2b((uint8_t *)r + bytes, CHECK_BYTES, (uint8_t *)r, bytes);
    int rc = store_write(registry_path(r->generation), r, bytes + CHECK_BYTES);
    if (!rc) generation = r->generation;
    free(r);
    return rc;
}

static int read_registry(unsigned g, struct registry **result)
{
    uint8_t *data;
    unsigned size;
    int rc = store_load(registry_path(g), &data, &size);
    if (rc) return rc;
    struct registry *r = (struct registry *)data;
    uint8_t check[CHECK_BYTES];
    if (size >= sizeof *r + CHECK_BYTES) {
        size -= CHECK_BYTES;
        crypto_blake2b(check, CHECK_BYTES, data, size);
        if (!crypto_verify32(check, data + size) && r->magic == REG_MAGIC &&
            (r->generation & 1) == g && r->generation &&
            !( (size - sizeof *r) % sizeof(struct receipt)) &&
            r->count == (size - sizeof *r) / sizeof(struct receipt)) {
            *result = r;
            return 0;
        }
    }
    free(data);
    return -EINVAL_;
}

static int restore_one(const struct receipt *row)
{
    if (!row->object || row->object > 0x0fffffff || row->name[BIN_NAME] ||
        !bin_name_valid(row->name)) return -EINVAL_;
    if (row->object > sequence) sequence = row->object;
    uint8_t digest[32];
    unsigned size;
    char version[10];
    int rc = repo_proof(row->serial, row->name, &size, digest, version);
    if (rc) return rc;
    if (size > repo_limit()) return -ENOMEM_;
    struct bin_image *p = kmalloc(MEM_PKG, sizeof *p);
    if (!p) return -ENOMEM_;
    memset(p, 0, sizeof *p);
    p->size = size;
    p->refs = p->persistent = 1;
    p->object_id = row->object;
    p->source_serial = row->serial;
    sprintf(p->disk_path,"%s%08X.ELF",repo_store(),row->object);
    if (repo_layout()) {
        FILINFO info;
        FRESULT fr=f_stat(p->disk_path,&info);
        if (fr==FR_NO_FILE) sprintf(p->disk_path,PKG_BIN "%s",row->name);
        else if (fr) { free(p); return fs_errno(fr); }
    }
    disk_images++;
    /* Authenticate the record at boot. Defer full file verification until
     * first read, before any ELF header or payload reaches the loader. */
    memcpy(p->digest, digest, sizeof digest);
    strcpy(p->version, version);
    rc = disk_open(p);
    if (!rc) rc = fs_errno(f_close(&read_file));
    if (!rc) rc = bin_publish(row->name, !strcmp(row->name, "pkg"), p);
    if (!rc) publish_name(p,row->name);
    bin_release(p);
    return rc;
}

void bin_restore(void)
{
    generation = 0;
    registry_failed = 0;
    struct registry *best = NULL;
    for (unsigned i = 0; i < 2; ++i) {
        struct registry *r;
        int rc = read_registry(i, &r);
        if (rc == -ENOENT_) continue;
        if (rc) {
            klog("pkg", "registry", errno_text(rc));
            if (rc != -EINVAL_) registry_failed = 1;
            continue;
        }
        if (!best || r->generation > best->generation) {
            free(best);
            best = r;
        } else free(r);
    }
    if (!best) return;
    generation = best->generation;
    restoring = 1;
    for (unsigned i = 0; i < best->count; ++i) {
        int rc = restore_one(&best->rows[i]);
        if (rc) {
            klog("pkg", "restore", errno_text(rc));
            registry_failed = 1;
        }
    }
    restoring = 0;
    free(best);
}

#ifdef PIOS_NOR_BOOT
/* Transfer ownership of an unpublished SD object to the update reader. */
int bin_seal_stage(struct bin_image *p)
{
    if(staging!=p || !disk_current(p) || f_tell(&stage_file)!=p->size ||
       f_close(&stage_file)!=FR_OK) return -EIO_;
    staging=NULL;
    return 0;
}
#endif
