#pragma once

struct sysconfig {
#define SYSCFG(key,old,current,limit) const char *key;
#include "pios/sysconfig.def"
#undef SYSCFG
    unsigned version;
};

/* Unmarked cards stay on one shared physical data set for old-slot rollback.
 * A present but uncommitted/unknown marker MUST NOT select either data set. */
const struct sysconfig *sysconfig_read(void);
/* Prevent USB first-boot provisioning over unmarked, partially migrated data. */
int sysconfig_provision_ok(const struct sysconfig *);
