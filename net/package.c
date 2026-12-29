#include "pios/bootctl.h"
#include "boot/vita/board.h"
/* Receive one bounded application into unpublished session storage. A ticket must
 * already be dispatched to the authenticated Arch peer before this module is called. */
#include "pios/memory.h"
#include <string.h>
#include "pios/bin.h"
#include "pios.h"
#include "pios/pkg.h"
#include "pios/proc.h"

#include <stdlib.h>
static struct {
    uint8_t *index;
    unsigned length;
    uint32_t ticket;
    struct bin_image *image;
    unsigned offset;
    uint8_t digest[32];
} transfer;

void pkg_discard(uint32_t ticket)
{
    if (transfer.ticket != ticket)
        return;
    free(transfer.index);
    if (transfer.image) bin_release(transfer.image);
    memset(&transfer, 0, sizeof transfer);
}
int pkg_progress(uint32_t ticket, unsigned *done, unsigned *total)
{
    if ((!transfer.image && !transfer.index) || transfer.ticket != ticket)
        return 0;
    *done = transfer.offset;
    *total = transfer.image ? transfer.image->size : transfer.length;
    return 1;
}

static int nibble(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}
static int decode(uint8_t *dst, const char *s, unsigned n)
{
    for (unsigned i = 0; i < n; i++) {
        int h = nibble(s[2 * i]), l = nibble(s[2 * i + 1]);
        if (h < 0 || l < 0)
            return -EINVAL_;
        dst[i] = (uint8_t)(16 * h + l);
    }
    return 0;
}
static int number(const char **s, unsigned *v)
{
    unsigned n = 0, len = 0;
    while (**s >= '0' && **s <= '9') {
        if (++len > 10 || n > (BIN_MAX_BYTES - (unsigned)(**s - '0')) / 10)
            return 0;
        n = n * 10 + (unsigned)(*(*s)++ - '0');
    }
    if (!len || **s != ' ')
        return 0;
    (*s)++;
    *v = n;
    return 1;
}
int pkg_write(uint32_t ticket, unsigned offset, const uint8_t *data, unsigned len)
{
    if (transfer.index && transfer.ticket == ticket) {
        if (!len || len > PKG_FRAGMENT || offset != transfer.offset ||
            len > transfer.length - offset) return -EINVAL_;
        memcpy(transfer.index + offset, data, len);
        transfer.offset += len;
        return 0;
    }
    if (!transfer.image || transfer.ticket != ticket || !len || len > PKG_FRAGMENT ||
        offset != transfer.offset || len > transfer.image->size - offset)
        return -EINVAL_;
    int rc = bin_write(transfer.image, offset, data, len);
    if (!rc) transfer.offset += len;
    return rc;
}

int pkg_receive(uint32_t ticket, const char *name, int update, const char *msg)
{
    if (!strcmp(msg, "not-found"))
        return -ENOENT_;
    if (!strcmp(msg, "denied"))
        return -EACCES_;
    if (!strcmp(msg, "invalid"))
        return -EINVAL_;
    if (!strcmp(msg, "io-error"))
        return -EIO_;
    if (!strncmp(msg, "begin ", 6)) {
        unsigned size;
        uint8_t digest[32];
        msg += 6;
        if (!number(&msg, &size) || size < 52 || size > repo_limit() || strlen(msg) != 64 ||
            decode(digest, msg, sizeof digest))
            return -EINVAL_;
        if (transfer.ticket && transfer.ticket != ticket) return -EAGAIN_;
        pkg_discard(ticket);
        if (repo_enabled()) {
            if (!*name) {
                if (size > heap_bytes) return -EINVAL_;
                transfer.index = kmalloc(MEM_PKG, size);
                if (!transfer.index) return -ENOMEM_;
                transfer.ticket = ticket;
                transfer.length = size;
                return 0;
            }
            const uint8_t *p = repo_record(name);
            if (!p || !repo_matches(p, size, digest)) return -EACCES_;
        }
        int rc;
        if (!strcmp(name,"kernel")) {
            if (!repo_enabled() || !update || size>SLOT_SIZE-AB_TRAILER) return -EINVAL_;
            rc=0;
        } else rc = bin_can_publish(name, update);
        if (rc)
            return rc;
        rc = bin_alloc(size, &transfer.image);
        if (rc)
            return rc;
        transfer.ticket = ticket;
        transfer.offset = 0;
        memcpy(transfer.digest, digest, sizeof digest);
        return 0;
    }
    if ((!transfer.image && !transfer.index) || transfer.ticket != ticket)
        return -EINVAL_;
    struct bin_image *img = transfer.image;
    if (!strncmp(msg, "part ", 5)) {
        unsigned offset;
        msg += 5;
        if (!number(&msg, &offset))
            return -EINVAL_;
        size_t hex = strlen(msg);
        if (offset != transfer.offset || !hex || hex > 80 || (hex & 1) ||
            hex / 2 > (img ? img->size : transfer.length) - offset)
            return -EINVAL_;
        uint8_t bytes[40];
        int rc = decode(bytes, msg, (unsigned)hex / 2);
        return rc ? rc : pkg_write(ticket, offset, bytes, (unsigned)hex / 2);
    }
    if (!img) {
        if (strcmp(msg, "end") || transfer.offset != transfer.length) return -EINVAL_;
        int rc = repo_accept_index(transfer.index, transfer.length);
        if (!rc) transfer.index = NULL;
        return rc ? rc : 1;
    }
    if (strcmp(msg, "end") || transfer.offset != img->size)
        return -EINVAL_;
    if (!strcmp(name,"kernel")) {
#ifdef PIOS_NOR_BOOT
        const uint8_t *p=repo_record(name);
        if (!p || !repo_matches(p,img->size,transfer.digest)) return -EACCES_;
        int err=live_start(img,transfer.digest,repo_version(p));
        return err ? err : 1;
#else
        return -ENOSYS_;
#endif
    }
    int rc = bin_verify(img, transfer.digest);
    if (rc)
        return rc;
    if (repo_enabled()) {
        const uint8_t *p = repo_record(name);
        if (!p || !repo_matches(p, img->size, transfer.digest) ||
            strcmp(img->version, repo_version(p))) return -EACCES_;
    }
#ifdef __arm__
    rc = proc_validate_app(img);
    if (!rc)
        rc = bin_publish(name, update, img);
    return rc ? rc : 1;
#else
    return -ENOSYS_; /* This simulator is not the ARM loader. */
#endif
}
