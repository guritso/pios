#pragma once
#include "../../crypto/monocypher.h"

/* Page-sized linked text blocks. Three slots suffice for a split (left,
 * right, successor). Grow the cache on demand, then evict by recency.
 * Disk offsets are signed in the PiOS seek ABI. Block zero is the head. */
enum { DATA = 4096 - 12, SLOTS = 8 };
struct block { int prev, next, count; char bytes[DATA]; };
_Static_assert(sizeof(struct block) == 4096, "page layout");
struct slot { struct block *b; int id, dirty; unsigned stamp; };
static struct block resident[3];
static struct slot cache[SLOTS];
static int slots, blocks, scratch = -1, disk_blocks, current_id, base_offset;
static char work[64];
static unsigned tick;
static uint8_t snapshot[32];

static void cleanup(void)
{
    if (scratch >= 0) {
        sys_close(scratch);
        sys_unlink(work);
        scratch = -1;
    }
}

static void stop_editor(const char *why) __attribute__((noreturn));
static void stop_editor(const char *why)
{
    cleanup();
    if (fb < 0) sys_ioctl(1,TIOCLEAVEALT,0);
    err_text(why);
    sys_exit(1);
}

static int open_work(void)
{
    if (scratch >= 0) return 1;
    unsigned pid = svc3(SYS_GETPID,0,0,0);
    for (int i = 0; i < 32; i++) {
        copy_str(work, "/sd/.nano-");
        for (int j = 0; j < 8; j++)
            work[10+j] = "0123456789abcdef"[(pid >> (4*j)) & 15];
        work[18] = '-';
        work[19] = "0123456789abcdef"[i/16];
        work[20] = "0123456789abcdef"[i%16];
        copy_str(work+21, ".tmp");
        scratch = sys_open(work, O_RDWR | O_CREAT | O_EXCL);
        if (scratch >= 0) return 1;
        if (scratch != -EEXIST_) break;
    }
    return 0;
}

static int store_block(int id, struct block *b)
{
    int off = id * 4096;
    return sys_lseek(scratch,off,SEEK_SET_) == off &&
        !write_all(scratch,(const char *)b,4096);
}

static struct slot *victim(void)
{
    struct slot *s = cache;
    for (int i = 1; i < slots; i++)
        if (cache[i].stamp < s->stamp) s = cache+i;
    if (s->dirty && !store_block(s->id,s->b))
        stop_editor("nano: scratch write failed");
    return s;
}

static struct block *fetch(int id, int modify)
{
    if (id < 0 || id >= blocks) stop_editor("nano: invalid block");
    struct slot *s = 0;
    for (int i = 0; i < slots; i++)
        if (cache[i].id == id) { s = cache+i; break; }
    if (!s) {
        s = victim();
        int off = id*4096;
        struct block *b = s->b;
        if (sys_lseek(scratch,off,SEEK_SET_) != off ||
            sys_read(scratch,b,4096) != 4096 || (unsigned)b->count > DATA ||
            b->prev < -1 || b->next < -1 || b->prev >= blocks || b->next >= blocks)
            stop_editor("nano: scratch read failed");
        s->id = id;
        s->dirty = 0;
    }
    s->stamp = ++tick;
    s->dirty |= modify;
    return s->b;
}

static int new_block(int prev, int next)
{
    if (blocks >= 0x7fffffff/4096) return -E2BIG_;
    struct slot *s = 0;
    if (slots < SLOTS && scratch < 0) {
        struct block *b = 0;
        if (slots < 3) b = resident+slots;
        else {
            long page = svc3(SYS_ALLOC_PAGE,0,0,0);
            if (page > 0) b = (struct block *)page;
        }
        if (b) { s = cache+slots++; s->b = b; }
    }
    if (!s) {
        if (!open_work()) return -ENOSPC_;
        /* The VFS forbids seeks past EOF. Materialize the initial cache
         * in ID order before reusing a slot, then append each new block. */
        while (disk_blocks < blocks) {
            struct block *b = fetch(disk_blocks,0);
            if (!store_block(disk_blocks,b)) return -ENOSPC_;
            disk_blocks++;
        }
        s = victim();
        static const char zero[512];
        if (sys_lseek(scratch,blocks*4096,SEEK_SET_) != blocks*4096) return -EIO_;
        for (int i = 0; i < 8; i++)
            if (write_all(scratch,zero,sizeof zero)) return -ENOSPC_;
        disk_blocks++;
    }
    s->id = blocks++;
    s->stamp = ++tick;
    s->dirty = 1;
    s->b->prev = prev;
    s->b->next = next;
    s->b->count = 0;
    return s->id;
}

/* A cached finger makes sequential reads linear, even after splits. */
static struct block *locate(int offset)
{
    for (int n = 0; n <= blocks; n++) {
        struct block *b = fetch(current_id,0);
        if (offset < base_offset) {
            current_id = b->prev;
            base_offset -= fetch(current_id,0)->count;
        } else if (offset >= base_offset + b->count && b->next >= 0) {
            base_offset += b->count;
            current_id = b->next;
        } else if (offset <= base_offset + b->count) return b;
        else break;
    }
    stop_editor("nano: inconsistent block map");
}

static char at(int offset)
{
    struct block *b = locate(offset);
    int i = offset-base_offset;
    if (i >= b->count) stop_editor("nano: invalid text offset");
    return b->bytes[i];
}

static void erase_byte(int p)
{
    locate(p);
    struct block *b = fetch(current_id,1);
    b->count--;
    for (int i = p-base_offset; i < b->count; i++) b->bytes[i] = b->bytes[i+1];
    len--;
    changed = 1;
}

static int insert_byte(char c)
{
    if (locate(pos)->count == DATA) {
        int old = current_id, next = fetch(old,0)->next;
        int id = new_block(old,next);
        if (id < 0) return 0;
        struct block *a = fetch(old,1), *b = fetch(id,1);
        a->next = id;
        b->count = DATA/2;
        a->count -= b->count;
        for (int i = 0; i < b->count; i++) b->bytes[i] = a->bytes[a->count+i];
        if (next >= 0) fetch(next,1)->prev = id;
        locate(pos);
    }
    struct block *b = fetch(current_id,1);
    int j = pos-base_offset;
    for (int i = b->count; i > j; i--) b->bytes[i] = b->bytes[i-1];
    b->bytes[j] = c;
    b->count++;
    pos++; len++; changed = 1;
    return 1;
}

static int load(void)
{
    int id = new_block(-1,-1);
    if (id < 0 || !*path) return id;
    int fd = sys_open(path,O_RDONLY);
    if (fd == -ENOENT_) return 0;
    if (fd < 0) return fd;
    exists = 1;
    crypto_blake2b_ctx hash;
    crypto_blake2b_init(&hash,32);
    int rc = 0;
    for (;;) {
        struct block *b = fetch(id,1);
        if (b->count == DATA) {
            int next = new_block(id,-1);
            if (next < 0) { rc = next; break; }
            fetch(id,1)->next = next;
            id = next;
            continue;
        }
        char *p = b->bytes+b->count;
        int n = sys_read(fd,p,DATA-b->count);
        if (n <= 0) { rc = n; break; }
        for (int i = 0; i < n; i++)
            if ((p[i] < 32 && p[i] != '\n' && p[i] != '\t') || p[i] > 126) rc = -EINVAL_;
        if (rc) break;
        crypto_blake2b_update(&hash,(uint8_t *)p,n);
        b->count += n;
        len += n;
    }
    crypto_blake2b_final(&hash,snapshot);
    int close_rc = sys_close(fd);
    return rc ? rc : close_rc;
}

static int unchanged(void)
{
    int fd = sys_open(path,O_RDONLY);
    if (fd < 0) return 0;
    uint8_t buf[512], digest[32];
    crypto_blake2b_ctx hash;
    crypto_blake2b_init(&hash,32);
    int n;
    while ((n = sys_read(fd,buf,sizeof buf)) > 0) crypto_blake2b_update(&hash,buf,n);
    crypto_blake2b_final(&hash,digest);
    if (sys_close(fd) || n) return 0;
    for (int i = 0; i < 32; i++) if (snapshot[i] != digest[i]) return 0;
    return 1;
}

static int stream_text(int fd, uint8_t *digest)
{
    crypto_blake2b_ctx hash;
    crypto_blake2b_init(&hash,32);
    int id = 0, remaining = len;
    for (int i = 0; i < blocks && id >= 0; i++) {
        struct block *b = fetch(id,0);
        if (b->count > remaining || write_all(fd,b->bytes,b->count)) return -EIO_;
        crypto_blake2b_update(&hash,(uint8_t *)b->bytes,b->count);
        remaining -= b->count;
        id = b->next;
    }
    crypto_blake2b_final(&hash,digest);
    return remaining || id >= 0 ? -EIO_ : 0;
}
