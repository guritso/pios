/* Included by applets.c. Test content, never the file extension. */
static int file_magic(const unsigned char *data, unsigned size, const char *magic)
{
    for (unsigned i = 0; magic[i]; ++i)
        if (i >= size || data[i] != (unsigned char)magic[i])
            return 0;
    return 1;
}

static const char *file_type(const unsigned char *data, unsigned size)
{
    static const char swap[] =
        "PiOS volatile swap v1\r\nARM pages:4096 slots:2048 header:512\r\n";
    if (!size)
        return "empty";
    if (size == 512 && file_magic(data, size, swap)) {
        for (unsigned i = sizeof swap - 1; i < size; ++i)
            if (data[i])
                return "data";
        return "PiOS swap file, version 1";
    }
    if (file_magic(data, size, "\177ELF")) {
        if (size >= 52 && data[4] == 1 && data[5] == 1 && data[6] == 1 &&
            data[16] == 2 && !data[17] && data[18] == 40 && !data[19])
            return "ELF 32-bit LSB executable, ARM";
        return "ELF";
    }
    if (file_magic(data, size, "\211PNG\r\n\032\n"))
        return "PNG image data";
    if (file_magic(data, size, "\377\330\377"))
        return "JPEG image data";
    if (file_magic(data, size, "GIF87a") || file_magic(data, size, "GIF89a"))
        return "GIF image data";
    if (file_magic(data, size, "%PDF-"))
        return "PDF document";
    if (file_magic(data, size, "\037\213\010"))
        return "gzip compressed data";
    for (unsigned i = 0; i < size; ++i) {
        unsigned c = data[i];
        if ((c < 32 || c > 126) && !(c >= 9 && c <= 13))
            return "data";
    }
    return "ASCII text";
}

static void cmd_file(int argc, char **argv)
{
    int i = 1;
    int brief = i < argc && (str_eq(argv[i], "-b") || str_eq(argv[i], "--brief"));
    i += brief;
    if (i < argc && str_eq(argv[i], "--"))
        ++i;
    else if (i < argc && argv[i][0] == '-') {
        fail(-EINVAL_);
        return;
    }
    if (i + 1 != argc || !argv[i][0]) {
        fail(-EINVAL_);
        return;
    }
    const char *path = argv[i];
    if (!brief) {
        put(path);
        put(": ");
    }
    int fd = sys_open(path, O_RDONLY | O_DIRECTORY);
    if (fd >= 0) {
        int rc = sys_close(fd);
        if (rc < 0)
            fail(rc);
        else
            put("directory");
        return;
    }
    /* FatFs can report ENOENT for a regular file opened as a directory. */
    if (fd != -ENOENT_ && fd != -ENOTDIR_) {
        fail(fd);
        return;
    }
    fd = sys_open(path, O_RDONLY);
    if (fd < 0) {
        fail(fd);
        return;
    }
    /* Sub-sector reads keep SD DMA on FatFs's own sector buffer. */
    unsigned char sample[512];
    unsigned used = 0;
    int rc = 0;
    while (used < sizeof sample) {
        unsigned left = sizeof sample - used;
        rc = sys_read(fd, sample + used, left > 256 ? 256 : left);
        if (rc <= 0)
            break;
        used += (unsigned)rc;
    }
    int closed = sys_close(fd);
    if (rc < 0 || closed < 0)
        fail(rc < 0 ? rc : closed);
    else
        put(file_type(sample, used));
}
