/* Only the selected ACL needs a BTstack key. Keep the directory index
 * address-only. All FAT access runs in the PAN task or at startup. */
#include "pios/memory.h"
#include <stdlib.h>
#define BOND_DIR "1:/etc/bluetooth"
#define LEGACY_KEY (pan_paths->old_bond)
#define NAP_FILE (pan_paths->target)

struct bond {
    struct bond *next;
    unsigned id;
    bd_addr_t addr;
};
static struct bond *bonds;
static unsigned last_id;

static struct bond *bond_find(const uint8_t *addr, unsigned id)
{
    for (struct bond *b = bonds; b; b = b->next)
        if (addr ? !memcmp(b->addr, addr, 6) : b->id == id)
            return b;
    return NULL;
}

static int bond_index(const uint8_t *addr)
{
    if (bond_find(addr, 0)) return 1;
    struct bond *b = kmalloc(MEM_NET, sizeof *b);
    if (!b) return 0;
    memcpy(b->addr, addr, 6);
    b->id = ++last_id;
    b->next = NULL;
    struct bond **end = &bonds;
    while (*end) end = &(*end)->next;
    *end = b;
    return 1;
}

static void bond_path(char *path, const uint8_t *a, const char *ext)
{
    snprintf(path, 48, BOND_DIR "/%02x%02x%02x%02x%02x%02x.%s",
             a[0], a[1], a[2], a[3], a[4], a[5], ext);
}

static int remove_file(const char *name)
{
    FRESULT rc = f_unlink(name);
    return rc == FR_OK || rc == FR_NO_FILE || rc == FR_NO_PATH;
}

static int valid_key(const uint8_t *r)
{
    return r[6] <= 8 && memcmp(r, (uint8_t[6]){0}, 6);
}

static int key_read(const char *path, uint8_t *r)
{
    return fat_read_record(path, r, 23) == 23 && valid_key(r);
}

/* FAT rename does not replace a destination. Keep the previous file
 * until the staged write has closed and been read back successfully. */
static int replace_record(const char *path, const char *tmp, const char *bak,
                          const uint8_t *data, unsigned len)
{
    FIL f;
    FILINFO info;
    UINT n = 0;
    uint8_t check[23];
    if (len > sizeof check || f_open(&f, tmp, FA_CREATE_ALWAYS | FA_WRITE)) return 0;
    int ok = !f_write(&f, data, len, &n) && n == len;
    if (f_close(&f) || !ok) return 0;
    ok = fat_read_record(tmp, check, len) == (int)len && !memcmp(check, data, len);
    crypto_wipe(check, sizeof check);
    if (!ok) return 0;
    FRESULT rc = f_stat(path, &info);
    if (rc == FR_OK) {
        if ((info.fattrib & AM_DIR) || !remove_file(bak) || f_rename(path, bak)) return 0;
    } else if (rc != FR_NO_FILE) return 0;
    if (f_rename(tmp, path)) {
        if (rc == FR_OK) f_rename(bak, path);
        return 0;
    }
    if (!remove_file(bak)) klog("pan", "backup", "cleanup failed");
    return 1;
}

static int bond_write(const uint8_t *r)
{
    char path[48], tmp[48], bak[48];
    bond_path(path, r, "key");
    bond_path(tmp, r, "tmp");
    bond_path(bak, r, "bak");
    return valid_key(r) && sysconfig_read()==pan_paths && ensure_dir("1:/etc") && ensure_dir(BOND_DIR) &&
           replace_record(path, tmp, bak, r, 23) && bond_index(r);
}

static void bond_init(void)
{
    DIR dir;
    FILINFO info;
    uint8_t r[23];
    char path[48], bak[48];
    if (key_read(LEGACY_KEY, r)) {
        bond_path(path, r, "key");
        FRESULT rc = f_stat(path, &info);
        if (rc == FR_NO_PATH || rc == FR_NO_FILE) {
            if (ensure_dir(BOND_DIR) && !f_rename(LEGACY_KEY, path))
                klog("pan", "bond", "migrated");
            else klog("pan", "bond", "migration failed");
        }
    }
    if (!f_opendir(&dir, BOND_DIR)) {
        FRESULT rc;
        while (!(rc = f_readdir(&dir, &info)) && *info.fname) {
            if ((info.fattrib & AM_DIR) || strlen(info.fname) != 16) continue;
            snprintf(path, sizeof path, BOND_DIR "/%s", info.fname);
            if (!key_read(path, r)) continue;
            bond_path(bak, r, "bak");
            char key[48];
            bond_path(key, r, "key");
            if (!strcmp(path, bak)) {
                FILINFO current;
                if (f_stat(key, &current) != FR_NO_FILE || f_rename(bak, key)) continue;
            } else if (strcmp(path, key)) continue;
            if (!bond_index(r)) { klog("pan", "bond", "out of memory"); break; }
        }
        if (rc) klog("pan", "bond", "directory error");
        f_closedir(&dir);
    }
    crypto_wipe(r, sizeof r);
}

static void bond_load(void)
{
    uint8_t r[23];
    char path[48];
    bond_path(path, nap, "key");
    restored_bond = bonded = 0;
    gap_drop_link_key_for_bd_addr(nap);
    int found = key_read(path, r);
    if (!found && !bond_find(nap, 0)) found = key_read(LEGACY_KEY, r);
    if (found && !memcmp(r, nap, 6)) {
        gap_store_link_key_for_bd_addr(nap, r + 7, (link_key_type_t)r[6]);
        restored_bond = bonded = 1;
    } else if (bond_find(nap, 0)) klog("pan", "bond", "read failed");
    crypto_wipe(r, sizeof r);
}

static void save_bond(void)
{
    uint8_t record[23], old[23];
    link_key_type_t type;
    if (!gap_get_link_key_for_bd_addr(nap, record + 7, &type)) return;
    memcpy(record, nap, 6);
    record[6] = type;
    char path[48];
    bond_path(path, nap, "key");
    if (!key_read(path, old) || memcmp(old, record, sizeof old)) {
        if (bond_write(record)) klog("pan", "bond", "saved");
        else { klog("pan", "bond", "SD write failed"); output("BT bond not saved"); }
    }
    restored_bond = bonded = 1;
    crypto_wipe(record, sizeof record);
    crypto_wipe(old, sizeof old);
}

static int bond_forget(const uint8_t *addr)
{
    char path[48];
    /* Do not allow an unmigrated duplicate to resurrect a forgotten peer. */
    uint8_t legacy[23];
    int matches = key_read(LEGACY_KEY, legacy) && !memcmp(legacy, addr, 6);
    crypto_wipe(legacy, sizeof legacy);
    if (matches && !remove_file(LEGACY_KEY)) return 0;
    bond_path(path, addr, "bak");
    if (!remove_file(path)) return 0;
    bond_path(path, addr, "tmp");
    if (!remove_file(path)) return 0;
    bond_path(path, addr, "key");
    if (!remove_file(path)) return 0;
    for (struct bond **p = &bonds; *p; p = &(*p)->next) {
        struct bond *b = *p;
        if (!memcmp(addr, b->addr, 6)) {
            *p = b->next;
            free(b);
            break;
        }
    }
    return 1;
}
