#pragma once
#include <stdint.h>
enum { PKG_FRAGMENT = 448 };
void pkg_discard(uint32_t ticket);
int pkg_progress(uint32_t ticket, unsigned *done, unsigned *total);
/* 0: accepted fragment; 1: published; negative: failed and unpublished. */
int pkg_receive(uint32_t ticket, const char *name, int update, const char *msg);
int pkg_write(uint32_t ticket, unsigned offset, const uint8_t *data, unsigned len);
