/* Read-only /bin: a resident shell plus verified, volatile package images.
 * An open descriptor keeps its original generation until the last close. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pios/bin.h"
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
static struct {
    char name[BIN_NAME + 1];
    struct bin_image *image;
} installed[BIN_SLOTS];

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
const char *bin_name(unsigned pos)
{
    if (pos < SYSTEM_COUNT)
        return system_names[pos];
    pos -= SYSTEM_COUNT;
    for (unsigned i = 0; i < BIN_SLOTS; i++) {
        if (!installed[i].image)
            continue;
        if (!pos)
            return installed[i].name;
        --pos;
    }
    return NULL;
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
        applet_image.data = apps_elf;
        applet_image.size = apps_elf_len;
        return &applet_image;
    }
    for (unsigned i = 0; i < BIN_SLOTS; i++)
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
    return base && !strncmp(p->disk_path, base, strlen(base)) &&
           p->disk_path[strlen(base)] == '/';
}

int bin_alloc(unsigned size, struct bin_image **out)
{
    if (size < 52 || size > BIN_MAX_BYTES)
        return -EINVAL_;
    const char *base = tmp_sd_path();
    unsigned bytes = base ? ((size + BIN_BLOCK - 1) / BIN_BLOCK) * BIN_DIGEST : size;
    struct bin_image *p = malloc(sizeof *p + bytes);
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
        if (staging != p || !disk_current(p) || f_tell(&stage_file) != p->size)
            return -EIO_;
        FRESULT fr = f_close(&stage_file);
        if (fr)
            return fs_errno(fr);
        staging = NULL;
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
            crypto_blake2b((uint8_t *)(p + 1) + off / BIN_BLOCK * BIN_DIGEST,
                           BIN_DIGEST, disk_block, n);
        }
        fr = f_close(&read_file);
        if (rc || fr)
            return rc ? rc : fs_errno(fr);
        crypto_blake2b_final(&ctx, hash);
    }
    if (crypto_verify32(expected, hash))
        return -EIO_;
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
    if (!p->verified)
        return -EIO_;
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
        if (crypto_verify16(digest, (const uint8_t *)(p + 1) + base / BIN_BLOCK * BIN_DIGEST)) {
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
        if (!detaching && disk_current(p))
            (void)f_unlink(p->disk_path);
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
    for (unsigned i = 0; i < BIN_SLOTS; ++i) {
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
    for (unsigned i = 0; i < BIN_SLOTS; ++i) {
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
    for (int i = 0; i < BIN_SLOTS; i++) {
        if (installed[i].image && !strcmp(installed[i].name, name))
            return update ? i : -EEXIST_;
        if (!installed[i].image && empty < 0)
            empty = i;
    }
    return update ? -ENOENT_ : empty < 0 ? -ENOSPC_ : empty;
}
int bin_can_publish(const char *name, int update)
{
    if (name && !strcmp(name, "pkg"))
        return update ? 0 : -EEXIST_;
    int slot = bin_slot(name, update);
    return slot < 0 ? slot : 0;
}
int bin_publish(const char *name, int update, struct bin_image *p)
{
    if (!p || !p->verified)
        return -EINVAL_;
    if (name && !strcmp(name, "pkg")) {
        if (!update)
            return -EEXIST_;
        struct bin_image *old = pkg_override;
        bin_hold(p);
        pkg_override = p;
        bin_release(old);
        return 0;
    }
    int i = bin_slot(name, update);
    if (i < 0)
        return i;
    struct bin_image *old = installed[i].image;
    bin_hold(p);
    strcpy(installed[i].name, name);
    installed[i].image = p;
    bin_release(old);
    return 0;
}

/* At most five lines of 12-byte names and nine-byte versions fit in MSG.
 * Only installed generations can be removed, including the pkg override. */
int bin_manage(unsigned op, const char *name, char *out)
{
    if (op > 1 || ((op || *name) && !bin_name_valid(name)))
        return -EINVAL_;
    if (*name && bin_reserved(name) && strcmp(name, "pkg"))
        return op ? -EROFS_ : -ENOENT_;
    char *end = out;
    for (unsigned i = 0; i <= BIN_SLOTS; i++) {
        const char *n = i ? installed[i - 1].name : "pkg";
        struct bin_image **slot = i ? &installed[i - 1].image : &pkg_override;
        struct bin_image *image = *slot;
        if ((i && !image) || (*name && strcmp(name, n)))
            continue;
        if (op) {
            if (!image)
                return -EROFS_;
            *slot = NULL;
            bin_release(image);
            sprintf(out, "removed %s", n);
            return 0;
        }
        const char *version = image ? image->version : "1.0.0";
        end += sprintf(end, "%s%s %s", end == out ? "" : "\n", n, *version ? version : "unknown");
    }
    return end == out ? -ENOENT_ : 0;
}
