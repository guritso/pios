#include "pios/memory.h"
#include <strings.h>
#include "config.h"
#include "pios.h"
#include "pios/storage.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#define CONFIG "1:/etc/ssh/sshd_config"
#define HOME "1:/root/"
#define DEFAULT_KEYS ".ssh/authorized_keys"

/* Serialize file reads in the cooperative loop. Never interpret a partial line. */
struct reader {
    FIL f;
    unsigned pos, n;
    char buf[256], line[512];
};
static int read_line(struct reader *r)
{
    unsigned n = 0;
    int invalid = 0;
    for (;;) {
        if (r->pos == r->n) {
            r->pos = 0;
            if (f_read(&r->f, r->buf, sizeof r->buf, &r->n))
                return -1;
            if (!r->n) {
                if (!n && !invalid)
                    return 0;
                break;
            }
        }
        char c = r->buf[r->pos++];
        if (c == '\n')
            break;
        if (!c || n == sizeof r->line - 1)
            invalid = 1;
        else
            r->line[n++] = c;
    }
    r->line[n] = 0;
    return invalid ? -2 : 1;
}

static int space(char c) { return c == ' ' || c == '\t' || c == '\r'; }
static char *word(char **p)
{
    while (space(**p))
        ++*p;
    char *s = *p;
    while (**p && !space(**p))
        ++*p;
    if (**p)
        *(*p)++ = 0;
    return s;
}
static int number(const char *s, unsigned *out)
{
    unsigned n = 0;
    while (*s) {
        if (*s < '0' || *s > '9')
            return 0;
        n = n * 10 + *s++ - '0';
        if (n > 65535)
            return 0;
    }
    *out = n;
    return n != 0;
}
static int yesno(const char *v, unsigned *out)
{
    if (!strcasecmp(v, "yes"))
        *out = 1;
    else if (!strcasecmp(v, "no"))
        *out = 0;
    else
        return 0;
    return 1;
}

static int parse(struct ssh_config *cfg, char *line, unsigned *root, unsigned *seen)
{
    char *comment = strchr(line, '#');
    if (comment)
        *comment = 0;
    char *key = word(&line);
    if (!*key)
        return 1;
    char *v = word(&line);
    if (!*v || *word(&line))
        return 0;
    static const char *const names[] = {"Port",
                                        "PasswordAuthentication",
                                        "PubkeyAuthentication",
                                        "PermitRootLogin",
                                        "AuthorizedKeysFile",
                                        "MaxAuthTries"};
    unsigned i = 0;
    while (i < sizeof names / sizeof *names && strcasecmp(key, names[i]))
        ++i;
    if (*seen & (1u << i))
        return 0;
    *seen |= 1u << i;
    switch (i) {
    case 0:
        return number(v, &cfg->port);
    case 1:
        return yesno(v, &cfg->password);
    case 2:
        return yesno(v, &cfg->pubkey);
    case 3:
        if (!strcasecmp(v, "prohibit-password")) {
            *root = 2;
            return 1;
        }
        return yesno(v, root);
    case 4:
        if (!strncmp(v, "/root/", 6))
            v += 6;
        if (strncmp(v, ".ssh/", 5) || !v[5] || strchr(v + 5, '/') || strchr(v, '\\') ||
            strchr(v, ':') || !strcmp(v + 5, ".") || !strcmp(v + 5, "..") ||
            strlen(v) + sizeof HOME > sizeof cfg->authorized)
            return 0;
        strcpy(cfg->authorized, HOME);
        strcat(cfg->authorized, v);
        return 1;
    case 5:
        return number(v, &cfg->max_tries);
    default:
        return 0;
    }
}

int ssh_config_load(struct ssh_config *cfg)
{
    *cfg = (struct ssh_config){22, 1, 1, 6, HOME DEFAULT_KEYS};
    struct reader *r = kcalloc(MEM_SSH, 1, sizeof *r);
    if (!r)
        return 0;
    FRESULT fr = f_open(&r->f, CONFIG, FA_READ);
    if (fr) {
        free(r);
        return fr == FR_NO_FILE || fr == FR_NO_PATH;
    }
    unsigned root = 1, seen = 0, line = 0;
    int rc;
    while ((rc = read_line(r)) == 1) {
        ++line;
        if (!parse(cfg, r->line, &root, &seen)) {
            rc = -1;
            break;
        }
    }
    if (f_close(&r->f))
        rc = -1;
    free(r);
    if (root != 1)
        cfg->password = 0;
    if (!root)
        cfg->pubkey = 0;
    if (rc || !(cfg->password || cfg->pubkey)) {
        char error[48];
        snprintf(error, sizeof error, "invalid or no login, line %u", line);
        klog("sshd", "sshd_config", error);
        return 0;
    }
    return 1;
}

/* Match the complete canonical wire key, never a comment or an option.
 * Options we cannot enforce (e.g. from= or command=) disqualify that line. */
int ssh_authorized(const char *path, const char *algorithm, const char *encoded)
{
    struct reader *r = kcalloc(MEM_SSH, 1, sizeof *r);
    if (!r)
        return -1;
    FRESULT fr = f_open(&r->f, path, FA_READ);
    if (fr) {
        free(r);
        return fr == FR_NO_FILE ? 0 : -1;
    }
    int found = 0, rc;
    while ((rc = read_line(r)) != 0) {
        if (rc == -1) {
            found = -1;
            break;
        }
        if (rc < 0)
            continue;
        char *p = r->line;
        if (!strcmp(word(&p), algorithm) && !strcmp(word(&p), encoded)) {
            found = 1;
            break;
        }
    }
    if (f_close(&r->f))
        found = -1;
    free(r);
    return found;
}
