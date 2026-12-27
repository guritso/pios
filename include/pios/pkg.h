#pragma once
#include <stdint.h>
enum { PKG_FRAGMENT = 448 };
void pkg_discard(uint32_t ticket);
int pkg_progress(uint32_t ticket, unsigned *done, unsigned *total);
/* 0: accepted fragment; 1: published; negative: failed and unpublished. */
int pkg_receive(uint32_t ticket, const char *name, int update, const char *msg);
int pkg_write(uint32_t ticket, unsigned offset, const uint8_t *data, unsigned len);
int repo_enabled(void);
int repo_ready(void);
int repo_url(const char *name, char *out);
int repo_list(const char *page, char *out);
#define REPO_MAX_INDEX 0x7fffffffu
void repo_detach(void);
void repo_restore(void);
unsigned repo_serial(void);
unsigned repo_limit(void);
int repo_proof(unsigned serial, const char *name, unsigned *size, uint8_t digest[32], char *version);
void bin_restore(void);
int store_write(const char *path, const void *data, unsigned size);
int store_load(const char *path, uint8_t **data, unsigned *size);
#define PKG_LEGACY "1:/PIOS-TMP/PKG/"
#define PKG_STORE "1:/var/lib/pkg/"
#define PKG_BIN "1:/usr/bin/"
int repo_layout(void);
const char *repo_store(void);
/* Ownership of data passes to the catalog only on success. */
int repo_accept_index(uint8_t *data, unsigned size);
const uint8_t *repo_record(const char *name);
unsigned repo_record_size(const uint8_t *p);
int repo_matches(const uint8_t *p, unsigned size, const uint8_t *digest);
const char *repo_version(const uint8_t *p);
