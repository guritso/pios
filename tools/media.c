/* Linux simulator. PIOS_SD_IMAGE is an existing disk image, never a device. */
#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

static int fd = -1;
static unsigned sectors;

int media_close(void)
{
    int old = fd;
    fd = -1;
    sectors = 0;
    return old == -1 ? 0 : close(old);
}

unsigned media_open(void)
{
    const char *path = getenv("PIOS_SD_IMAGE");
    if (!path || fd >= 0)
        return sectors;

    struct stat info;
    int handle = open(path, O_PATH | O_NOFOLLOW | O_CLOEXEC);
    if (handle < 0)
        return 0;
    if (fstat(handle, &info) || !S_ISREG(info.st_mode) || info.st_nlink != 1 ||
        info.st_uid != getuid() || info.st_size <= 0 || info.st_size % 512 ||
        info.st_size / 512 > UINT32_MAX) {
        close(handle);
        return 0;
    }
    char pinned[64];
    snprintf(pinned, sizeof pinned, "/proc/self/fd/%d", handle);
    fd = open(pinned, O_RDWR | O_CLOEXEC);
    close(handle);
    uint8_t sig[2];
    if (fd < 0 || flock(fd, LOCK_EX | LOCK_NB) || pread(fd, sig, 2, 510) != 2 ||
        sig[0] != 0x55 || sig[1] != 0xaa) {
        media_close();
        return 0;
    }
    sectors = info.st_size / 512;
    return sectors;
}

static int valid(unsigned lba)
{
    struct stat info;
    return lba < sectors && !fstat(fd, &info) && info.st_size == (off_t)sectors * 512;
}

int media_read(unsigned lba, uint8_t *dst)
{
    return dst && valid(lba) && pread(fd, dst, 512, (off_t)lba * 512) == 512 ? 0 : -1;
}

int media_write(unsigned lba, const uint8_t *src)
{
    if (!src || !valid(lba) || pwrite(fd, src, 512, (off_t)lba * 512) != 512)
        return -1;
    return fdatasync(fd);
}
