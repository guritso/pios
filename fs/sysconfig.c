#include "pios/sysconfig.h"
#include "pios/storage.h"
#include <string.h>

static const struct sysconfig legacy = {
#define SYSCFG(key,old,current,limit) .key = "1:/" old,
#include "pios/sysconfig.def"
#undef SYSCFG
    .version = 2
};
static const struct sysconfig current = {
#define SYSCFG(key,old,current,limit) .key = "1:/" current,
#include "pios/sysconfig.def"
#undef SYSCFG
    .version = 3
};

const struct sysconfig *sysconfig_read(void)
{
    static const char mark[] = "PIOS-SYSCFG3\n";
    FILINFO info;
    char data[sizeof mark - 1];
    FRESULT rc = f_stat("1:/etc/pios/syscfg3", &info);
    if (rc == FR_NO_FILE || rc == FR_NO_PATH) return &legacy;
    if (rc || !(info.fattrib & AM_DIR) ||
        fat_read_record("1:/etc/pios/syscfg3/READY", data, sizeof data) != sizeof data ||
        memcmp(data, mark, sizeof data)) return NULL;
    return &current;
}

int sysconfig_provision_ok(const struct sysconfig *cfg)
{
    if (!cfg) return 0;
    FILINFO info;
    FRESULT key=f_stat(cfg->host,&info);
    if (key==FR_OK && (info.fattrib&AM_DIR)) return 0;
    FRESULT pass=f_stat(cfg->password,&info);
    if (pass==FR_OK && (info.fattrib&AM_DIR)) return 0;
    if ((key==FR_OK)!=(pass==FR_OK) ||
        (key && key!=FR_NO_FILE && key!=FR_NO_PATH) ||
        (pass && pass!=FR_NO_FILE && pass!=FR_NO_PATH)) return 0;
    /* Refuse to make a new identity if the marker was lost or incorrectly
     * copied to an old card. Neither copy is silently chosen for provisioning. */
    const struct sysconfig *other=cfg==&current?&legacy:&current;
    const char *paths[] = { other->host, other->password, other->seed, other->target };
    for (unsigned i=0; i<sizeof paths/sizeof *paths; i++) {
        FRESULT rc=f_stat(paths[i],&info);
        if (rc!=FR_NO_FILE && rc!=FR_NO_PATH) return 0;
    }
    return 1;
}
