/* Receive one bounded application into unpublished session storage. A ticket must
 * already be dispatched to the authenticated Arch peer before this module is called. */
#include <string.h>
#include "pios/bin.h"
#include "pios/pkg.h"
#include "pios/proc.h"

static struct {
    uint32_t ticket;
    struct bin_image *image;
    unsigned offset;
    uint8_t digest[32];
} transfer;

void pkg_discard(uint32_t ticket)
{
    if (!transfer.image || transfer.ticket != ticket)
        return;
    bin_release(transfer.image);
    memset(&transfer, 0, sizeof transfer);
}
int pkg_progress(uint32_t ticket, unsigned *done, unsigned *total)
{
    if (!transfer.image || transfer.ticket != ticket)
        return 0;
    *done = transfer.offset;
    *total = transfer.image->size;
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
        if (++len > 6) /* The size and text fragment offset can exceed 99999. */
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
        if (!number(&msg, &size) || size < 52 || size > BIN_MAX_BYTES || strlen(msg) != 64 ||
            decode(digest, msg, sizeof digest))
            return -EINVAL_;
        int rc = bin_can_publish(name, update);
        if (rc)
            return rc;
        if (transfer.image && transfer.ticket != ticket)
            return -EAGAIN_;
        pkg_discard(ticket);
        rc = bin_alloc(size, &transfer.image);
        if (rc)
            return rc;
        transfer.ticket = ticket;
        transfer.offset = 0;
        memcpy(transfer.digest, digest, sizeof digest);
        return 0;
    }
    if (!transfer.image || transfer.ticket != ticket)
        return -EINVAL_;
    struct bin_image *img = transfer.image;
    if (!strncmp(msg, "part ", 5)) {
        unsigned offset;
        msg += 5;
        if (!number(&msg, &offset))
            return -EINVAL_;
        size_t hex = strlen(msg);
        if (offset != transfer.offset || !hex || hex > 80 || (hex & 1) ||
            hex / 2 > img->size - offset)
            return -EINVAL_;
        uint8_t bytes[40];
        int rc = decode(bytes, msg, (unsigned)hex / 2);
        return rc ? rc : pkg_write(ticket, offset, bytes, (unsigned)hex / 2);
    }
    if (strcmp(msg, "end") || transfer.offset != img->size)
        return -EINVAL_;
    int rc = bin_verify(img, transfer.digest);
    if (rc)
        return rc;
#ifdef __arm__
    rc = proc_validate_app(img);
    if (!rc)
        rc = bin_publish(name, update, img);
    return rc ? rc : 1;
#else
    return -ENOSYS_; /* This simulator is not the ARM loader. */
#endif
}
