#pragma once
#include <stdint.h>

/* File bytes, not a reservation. RAM updates may hold two generations. */
enum { BIN_MAX_BYTES = 128 * 1024, BIN_SLOTS = 4, BIN_NAME = 12 };
struct bin_image {
    const uint8_t *data;
    unsigned size, refs;
    char disk_path[36]; /* Empty for embedded or RAM images. */
    int verified;
};
int bin_path(const char *path);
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
