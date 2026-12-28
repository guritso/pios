/* Fixed PiOS volumes. Validate the entire table before applying any entry. */
#include <string.h>
#include "pios.h"
#include "pios/fd.h"
#include "pios/storage.h"
#include "pios/swap.h"

enum { TMP, RAM_SWAP, SD_SWAP, TIERS };
struct entry {
    const char *source;
    unsigned kib;
    int noauto, nofail;
};

static unsigned parse_size(const char *p)
{
    unsigned n = 0;
    while (*p >= '0' && *p <= '9') {
        n = n * 10 + (*p++ - '0');
        if (n > 8192) return 0;
    }
    if (!strcmp(p, "M")) return n * 1024;
    return !*p || !strcmp(p, "K") ? n : 0;
}

static int parse_line(char *line, struct entry *table)
{
    char *fields[6];
    unsigned count = 0;
    while (*line) {
        if (*line == '#') break;
        if (*line == ' ' || *line == '\t' || *line == '\r') { ++line; continue; }
        if (count == 6) return -EINVAL_;
        fields[count++] = line;
        while (*line && *line != ' ' && *line != '\t' && *line != '\r') ++line;
        if (*line) *line++ = 0;
    }
    if (!count) return 0;
    if (count < 4 || (count > 4 && strcmp(fields[4],"0")) ||
        (count > 5 && strcmp(fields[5],"0"))) return -EINVAL_;

    const char *src = fields[0];
    int tier;
    if (!strcmp(fields[2],"swap") && !strcmp(fields[1],"none")) {
        if (!strcmp(src,"ram")) tier = RAM_SWAP;
        else {
            char path[PATH_CAP];
            if (strcmp(src,"/swap") && (strncmp(src,"/sd/",4) || !src[4] ||
                !vfs_canon("/",src,path) || strcmp(src,path) || tmp_sd_reserved(src))) return -EINVAL_;
            tier = SD_SWAP;
        }
    } else if (!strcmp(src,"/sd") && !strcmp(fields[1],"/tmp") &&
               !strcmp(fields[2],"vfat")) tier = TMP;
    else return -EINVAL_;

    struct entry *e = &table[tier];
    if (e->source) return -EINVAL_;
    e->source = src;
    unsigned limit = tier == RAM_SWAP ? 256 : 8192;
    char *opt = fields[3];
    while (opt) {
        char *next = strchr(opt, ',');
        if (next) *next++ = 0;
        if (!strcmp(opt,"noauto")) e->noauto = 1;
        else if (!strcmp(opt,"nofail")) e->nofail = 1;
        else if (tier != TMP && !strncmp(opt,"size=",5) && !e->kib) {
            e->kib = parse_size(opt+5);
            if (!e->kib || e->kib > limit || e->kib % 4) return -EINVAL_;
        } else if (strcmp(opt,"defaults") && (tier == TMP || strcmp(opt,"sw")))
            return -EINVAL_;
        opt = next;
    }
    if (!e->kib) e->kib = limit;
    return 0;
}

static int apply(int first, int end, int boot)
{
    /* Filesystem services are serialized. Keep the text off the SVC stack. */
    static char buf[513];
    struct entry table[TIERS] = {0};
    int err = sd_read_fstab(buf, sizeof buf - 1);
    if (boot && err == -ENOENT_) {
        int rc = tmp_mount_sd();
        console_boot_status(rc, rc < 0 ? "Mount" : rc > 0 ? "Mounting" : "Mounted", "/tmp");
        return rc;
    }
    char *p = buf;
    while (!err && p && *p) {
        char *next = strchr(p, '\n');
        if (next) *next++ = 0;
        err = parse_line(p, table);
        p = next;
    }
    if (err) {
        klog("fstab","/etc/fstab",errno_text(err));
        if (boot) console_boot_status(err, "Apply", "/etc/fstab");
        return err;
    }

    if (boot && !table[TMP].source) table[TMP].source = "/sd";
    for (int i = first; i < end; ++i) {
        struct entry *e = &table[i];
        if (!e->source || e->noauto) continue;
        int rc = i == TMP ? tmp_mount_sd() :
                 i == RAM_SWAP ? swap_enable_ram(e->kib) : swap_enable_sd(e->source,e->kib);
        klog("fstab", i == TMP ? "/tmp" : e->source, rc > 0 ? "pending" : errno_text(rc));
        if (boot)
            console_boot_status(rc, i == TMP ?
                (rc < 0 ? "Mount" : rc > 0 ? "Mounting" : "Mounted") :
                (rc < 0 ? "Enable" : rc > 0 ? "Enabling" : "Enabled"),
                i == TMP ? "/tmp" : e->source);
        if (rc < 0 && !e->nofail && !err) err = rc;
    }
    return err;
}

int fstab_apply(int swaps)
{
    if (swaps != 0 && swaps != 1) return -EINVAL_;
    return swaps ? apply(RAM_SWAP,TIERS,0) : apply(TMP,RAM_SWAP,0);
}

__attribute__((noinline,used)) void fstab_boot(void)
{
    (void)apply(TMP,TIERS,1);
}
