#pragma once
/* Provision at build time. Empty URL selects the legacy development catalog.
 * Each signing key must belong to only one repository and ABI. */
#define PIOS_REPO_URL ""
#define PIOS_REPO_KEY {0}
#define PIOS_REPO_MIN_SERIAL 1u
#include <stdint.h>
struct source_config {
    char base[81];
    uint8_t key[32];
    uint32_t floor;
};
extern struct source_config repo_source;
