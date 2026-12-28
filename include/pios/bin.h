#pragma once
#include <stdint.h>

/* One aligned record stays inside a verification block even after stripping. */
#define PIOS_PACKAGE_VERSION(v) \
    _Static_assert(sizeof("PIOSV:" v) <= 16, "package version too long"); \
    static const char pios_version_record[16] \
        __attribute__((used, retain, aligned(16))) = "PIOSV:" v

/* File bytes, not a reservation. RAM updates may hold two generations. */
enum { BIN_MAX_BYTES = 0x7fffffff, BIN_NAME = 60 };
struct bin_image {
    const uint8_t *data;
    unsigned size, refs;
    char disk_path[BIN_NAME+16]; /* Empty for embedded or RAM images. */
    char version[10];
    int verified;
    unsigned object_id, source_serial;
    int persistent;
    uint8_t digest[32];
    uint8_t *blocks;
};
int bin_path(const char *path);
unsigned bin_inode(const char *path);
int bin_name_valid(const char *name);
int bin_reserved(const char *name);
const char *bin_name(unsigned pos);
struct bin_image *bin_lookup(const char *path);
void bin_hold(struct bin_image *image);
void bin_release(struct bin_image *image);
int bin_alloc(unsigned size, struct bin_image **out);
int bin_write(struct bin_image *image, unsigned offset, const void *data, unsigned length);
int bin_read(struct bin_image *image, unsigned offset, void *data, unsigned length);
int bin_verify(struct bin_image *image, const uint8_t expected[32]);
int bin_tmp_detach(void);
int bin_can_publish(const char *name, int update);
int bin_publish(const char *name, int update, struct bin_image *image);
int bin_manage(unsigned op, const char *name, char *out);
int bin_seal_stage(struct bin_image *p);
