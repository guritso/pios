/* Freestanding PiOS user program. Verify the inbox without loading an
 * untrusted image as an executable or changing the selected boot slot. */
#include "user.h"
#include "ab.h"
#include "crypto/monocypher.h"

static const uint8_t key[32] = {
#include "ab_public.inc"
};
static uint8_t chunk[2048];

static int read_all(int fd, uint8_t *buf, unsigned length)
{
    while (length) {
        int n = sys_read(fd, buf, length);
        if (n <= 0 || (unsigned)n > length) return 0;
        buf += n;
        length -= n;
    }
    return 1;
}

static int verify_file(int fd)
{
    uint8_t header[AB_HEADER], digest[32];
    int size = sys_lseek(fd, 0, SEEK_END_);
    if (size <= AB_HEADER || size > 1024*1024-AB_TRAILER ||
        sys_lseek(fd, 0, SEEK_SET_) || !read_all(fd,header,AB_HEADER) ||
        !ab_header_ok(header,size,key)) return 0;
    crypto_blake2b_ctx ctx;
    crypto_blake2b_init(&ctx,32);
    unsigned left = size-AB_HEADER;
    while (left) {
        unsigned n = left < sizeof chunk ? left : sizeof chunk;
        if (!read_all(fd,chunk,n)) return 0;
        crypto_blake2b_update(&ctx,chunk,n);
        left -= n;
    }
    crypto_blake2b_final(&ctx,digest);
    return !crypto_verify32(digest,header+16) && sys_read(fd,chunk,1)==0;
}

void _start(void)
{
    int fd = sys_open("/sd/update.pab",O_RDONLY);
    if (fd<0) {
        err_text("Cannot open update.pab\n");
        sys_exit(2);
    }
    int ok = verify_file(fd);
    if (sys_close(fd)<0 || !ok) {
        err_text("Kernel check failed\n");
        sys_exit(1);
    }
    const char msg[] = "Signed kernel verified\n";
    sys_write(1,msg,sizeof msg-1);
    sys_exit(0);
}
