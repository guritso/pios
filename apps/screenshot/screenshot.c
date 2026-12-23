#define CLI_VERSION "1.1.0"
#include "cli.h"
#include "pios/bin.h"
#include "pios/display.h"
#include "pios/light.h"

PIOS_PACKAGE_VERSION(CLI_VERSION);

static const char folder[] = "/sd/pictures/screenshot/";
static const char basename_template[] = "shot-00000000-000.png";

enum { ROW_BYTES = 1 + FB_WIDTH * 3, TRANSFER_MAX = 128 * 1024 };
static uint8_t snapshot[FB_BYTES];
static uint8_t block[ROW_BYTES + 11];

static uint32_t crc_update(uint32_t crc, const uint8_t *data, unsigned size)
{
    static const uint32_t table[16] = {
        0x00000000,0x1db71064,0x3b6e20c8,0x26d930ac,0x76dc4190,0x6b6b51f4,0x4db26158,0x5005713c,
        0xedb88320,0xf00f9344,0xd6d6a3e8,0xcb61b38c,0x9b64c2b0,0x86d3d2d4,0xa00ae278,0xbdbdf21c,
    };
    while (size--) {
        crc ^= *data++;
        crc = (crc >> 4) ^ table[crc & 15];
        crc = (crc >> 4) ^ table[crc & 15];
    }
    return crc;
}

static int write_all(int fd, const void *data, unsigned size)
{
    const uint8_t *p = data;
    while (size) {
        int count = sys_write(fd, p, size);
        if (count == -EINTR_) continue;
        if (count < 0) return count;
        if (!count || (unsigned)count > size) return -EIO_;
        p += count;
        size -= (unsigned)count;
    }
    return 0;
}

static void be32(uint8_t *out, uint32_t n)
{
    out[0] = n >> 24; out[1] = n >> 16; out[2] = n >> 8; out[3] = n;
}

static int chunk(int fd, const char *type, const uint8_t *data, unsigned bytes)
{
    uint8_t n[4];
    be32(n, bytes);
    uint32_t crc = crc_update(~0u, (const uint8_t *)type, 4);
    crc = crc_update(crc, data, bytes);
    int rc = write_all(fd, n, 4);
    if (rc >= 0) rc = write_all(fd, type, 4);
    if (rc >= 0) rc = write_all(fd, data, bytes);
    be32(n, ~crc);
    if (rc >= 0) rc = write_all(fd, n, 4);
    return rc;
}

static int write_png(int fd)
{
    const uint8_t signature[] = {137, 80, 78, 71, 13, 10, 26, 10};
    uint8_t header[13] = {0};
    be32(header, FB_WIDTH); be32(header + 4, FB_HEIGHT);
    header[8] = 8; header[9] = 2; /* 8-bit RGB, non-interlaced. */
    int rc = write_all(fd, signature, sizeof signature);
    if (rc >= 0) rc = chunk(fd, "IHDR", header, sizeof header);
    if (rc < 0) return rc;
    uint8_t five[32], six[64];
    for (unsigned i = 0; i < sizeof five; ++i) five[i] = i * 255 / 31;
    for (unsigned i = 0; i < sizeof six; ++i) six[i] = i * 255 / 63;
    uint32_t a = 1, b = 0;
    const uint8_t *src = snapshot;
    for (unsigned y = 0; y < FB_HEIGHT; ++y) {
        uint8_t *p = block;
        if (!y) { *p++ = 0x78; *p++ = 0x01; } /* zlib, stored DEFLATE blocks. */
        int last = y + 1 == FB_HEIGHT;
        *p++ = last;
        unsigned inverse = ROW_BYTES ^ 65535u;
        *p++ = ROW_BYTES & 255; *p++ = ROW_BYTES >> 8;
        *p++ = inverse & 255; *p++ = inverse >> 8;
        const uint8_t *row = p;
        *p++ = 0; /* PNG filter: None. */
        for (unsigned x = 0; x < FB_WIDTH; ++x) {
            unsigned rgb = src[0] | (unsigned)src[1] << 8;
            src += 2;
            *p++ = five[rgb >> 11];
            *p++ = six[(rgb >> 5) & 63];
            *p++ = five[rgb & 31];
        }
        for (unsigned i = 0; i < ROW_BYTES; ++i) {
            a += row[i]; if (a >= 65521) a -= 65521;
            b += a; if (b >= 65521) b -= 65521;
        }
        if (last) { be32(p, (b << 16) | a); p += 4; }
        rc = chunk(fd, "IDAT", block, (unsigned)(p - block));
        if (rc < 0) return rc;
    }
    return chunk(fd, "IEND", 0, 0);
}

static void hex(char *dst, uint32_t value)
{
    const char alphabet[] = "0123456789abcdef";
    for (unsigned i = 0; i < 8; ++i) dst[i] = alphabet[(value >> (28 - i * 4)) & 15];
}

static int uptime(uint32_t *now)
{
    char text[24];
    int fd = sys_open("/proc/uptime", O_RDONLY);
    if (fd < 0) return fd;
    int n = sys_read(fd, text, sizeof text);
    sys_close(fd);
    uint32_t value = 0;
    int i = 0;
    while (i < n && text[i] >= '0' && text[i] <= '9') value = value * 10 + (text[i++] - '0');
    if (!i || i >= n || text[i] != ' ') return n < 0 ? n : -EIO_;
    *now = value;
    return 0;
}

static int ensure_dir(const char *path)
{
    int rc = sys_mkdir(path);
    if (rc != -EEXIST_) return rc;
    int fd = sys_open(path, O_RDONLY | O_DIRECTORY);
    return fd < 0 ? fd : sys_close(fd);
}

static int report(int rc)
{
    err_text("screenshot: ");
    put_err(rc);
    err_text("\n");
    return 1;
}

static int capture(void)
{
    int rc = (int)svc3(SYS_DISPLAY_CAPTURE, (uintptr_t)snapshot, FB_BYTES, 0);
    if (rc == -ENOSYS_) {
        err_text("screenshot: this kernel has no display capture API\n");
        return 1;
    }
    if (rc >= 0) rc = ensure_dir("/sd/pictures");
    if (rc >= 0) rc = ensure_dir("/sd/pictures/screenshot");
    uint32_t now;
    if (rc >= 0) rc = uptime(&now);
    if (rc < 0) return report(rc);
    char path[sizeof folder + sizeof basename_template - 1];
    unsigned pos = 0;
    while (folder[pos]) { path[pos] = folder[pos]; ++pos; }
    for (unsigned i = 0; i < sizeof basename_template; ++i)
        path[pos + i] = basename_template[i];
    hex(path + pos + 5, now);

    char staged[sizeof path + 1];
    int fd = -EEXIST_;
    for (unsigned n = 0; n < 1000 && fd == -EEXIST_; ++n) {
        path[pos+14] = '0' + n/100;
        path[pos+15] = '0' + (n/10)%10;
        path[pos+16] = '0' + n%10;
        int present = sys_open(path, O_RDONLY);
        if (present >= 0) { sys_close(present); continue; }
        if (present == -EISDIR_) continue;
        if (present != -ENOENT_) return report(present);
        present = sys_open(path, O_RDONLY | O_DIRECTORY);
        if (present >= 0) { sys_close(present); continue; }
        if (present != -ENOENT_ && present != -ENOTDIR_) return report(present);
        for (unsigned i = 0; i < pos + 17; ++i) staged[i] = path[i];
        const char ext[] = ".part";
        for (unsigned i = 0; i < sizeof ext; ++i) staged[pos + 17 + i] = ext[i];
        fd = sys_open(staged, O_WRONLY | O_CREAT | O_EXCL);
    }
    if (fd < 0) return report(fd);
    rc = write_png(fd);
    int close_result = sys_close(fd);
    if (rc >= 0) rc = close_result;
    /* Only a fully synced file gets the final .png name. FAT rename
     * refuses to replace an existing file on the same volume. */
    if (rc >= 0) rc = sys_move(staged, path, 1);
    if (rc != 0) {
        sys_unlink(staged);
        return report(rc < 0 ? rc : -EIO_);
    }
    fd = sys_open(path, O_RDONLY);
    if (fd < 0) return report(fd);
    sys_close(fd);
    /* A successful saved image gets a short shutter-like backlight pulse.
     * Older kernels may not implement this optional feedback operation. */
    (void)svc3(SYS_LIGHT, LIGHT_DISPLAY_PULSE, 25, 120);
    put("Saved "); put(path); put("\n");
    return 0;
}

static int valid_path(const char *path)
{
    unsigned n = 0;
    while (folder[n] && path[n] == folder[n]) ++n;
    if (folder[n]) return 0;
    path += n;
    for (unsigned i = 0; i < sizeof basename_template; ++i) {
        char c = path[i];
        if (i >= 5 && i < 13) {
            if (!(c >= '0' && c <= '9') && !(c >= 'a' && c <= 'f')) return 0;
        } else if (i >= 14 && i <= 16) {
            if (c < '0' || c > '9') return 0;
        } else if (c != basename_template[i]) return 0;
    }
    return 1;
}

static int export(const char *path)
{
    if (!valid_path(path)) { err_text("screenshot: expected a saved screenshot path\n"); return 2; }
    int fd = sys_open(path, O_RDONLY);
    if (fd < 0) return report(fd);
    int size = sys_lseek(fd, 0, SEEK_END_);
    if (size < 8 || size > TRANSFER_MAX || sys_lseek(fd, 0, SEEK_SET_) != 0) {
        sys_close(fd);
        err_text("screenshot: invalid file size\n");
        return 1;
    }
    const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    uint8_t bytes[48];
    char line[65];
    uint32_t crc = ~0u;
    unsigned offset = 0, used = 0;
    int rc = 0;
    put("PIOS-PNG BEGIN "); put_uint(size); put("\n");
    while (offset < (unsigned)size) {
        unsigned want = (unsigned)size - offset;
        if (want > sizeof bytes) want = sizeof bytes;
        int n = sys_read(fd, bytes + used, want - used);
        if (n == -EINTR_) continue;
        if (n <= 0 || (unsigned)n > want - used) { rc = n < 0 ? n : -EIO_; break; }
        used += (unsigned)n;
        if (used < want) continue;
        unsigned out = 0;
        crc = crc_update(crc, bytes, used);
        for (unsigned i = 0; i < used; i += 3) {
            unsigned has_b = i + 1 < used, has_c = i + 2 < used;
            unsigned word = (unsigned)bytes[i] << 16;
            if (has_b) word |= (unsigned)bytes[i + 1] << 8;
            if (has_c) word |= bytes[i + 2];
            line[out++] = alphabet[word >> 18];
            line[out++] = alphabet[(word >> 12) & 63];
            line[out++] = has_b ? alphabet[(word >> 6) & 63] : '=';
            line[out++] = has_c ? alphabet[word & 63] : '=';
        }
        line[out++] = '\n';
        rc = write_all(1, line, out);
        if (rc < 0) break;
        offset += used;
        used = 0;
    }
    sys_close(fd);
    if (rc < 0) return report(rc);
    char check[9];
    hex(check, ~crc); check[8] = 0;
    put("PIOS-PNG END "); put(check); put("\n");
    return 0;
}

__attribute__((noreturn)) void _start(int argc, char **argv)
{
    const char *usage = "screenshot\nscreenshot --base64 /sd/pictures/screenshot/<file>.png";
    if (argc == 2 && cli_info("screenshot", argv[1], usage, 1)) sys_exit(0);
    if (argc == 1) sys_exit(capture());
    if (argc == 3 && str_eq(argv[1], "--base64")) sys_exit(export(argv[2]));
    err_text("Usage: "); err_text(usage); err_text("\n");
    sys_exit(2);
}
