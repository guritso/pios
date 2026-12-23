#pragma once
#include "user.h"

/* The loader supplies envp in r2. Mutable strings belong to this process. */
struct environment {
    char data[PROC_ENV_BYTES];
    unsigned used, count;
};
extern struct environment process_env;
extern char *environ[PROC_ENVC + 1];

static inline void env_index(void)
{
    unsigned off = 0;
    for (unsigned i = 0; i < process_env.count; i++) {
        environ[i] = process_env.data + off;
        off += text_len(environ[i]) + 1;
    }
    environ[process_env.count] = 0;
}

static inline void env_init(char **envp)
{
    process_env.used = process_env.count = 0;
    while (envp && *envp && process_env.count < PROC_ENVC) {
        unsigned n = text_len(*envp) + 1;
        if (n > PROC_ENV_BYTES - process_env.used) break;
        copy_str(process_env.data + process_env.used, *envp++);
        process_env.used += n;
        process_env.count++;
    }
    env_index();
}

static inline char *getenv(const char *name)
{
    for (unsigned i = 0; environ[i]; i++) {
        char *s = environ[i];
        unsigned j = 0;
        while (name[j] && s[j] == name[j]) j++;
        if (!name[j] && s[j] == '=') return s + j + 1;
    }
    return 0;
}

static inline int env_change(const char *name, const char *value, int overwrite)
{
    unsigned n = text_len(name);
    if (!n) return -EINVAL_;
    for (unsigned i = 0; i < n; ++i) if (name[i] == '=') return -EINVAL_;
    char *old = getenv(name);
    if (old && !overwrite) return 0;
    unsigned drop = old ? n + text_len(old) + 2 : 0;
    unsigned add = value ? n + text_len(value) + 2 : 0;
    if (add > PROC_ENV_BYTES - process_env.used + drop ||
        (!old && value && process_env.count == PROC_ENVC)) return -E2BIG_;
    char entry[PROC_ENV_BYTES];
    if (value) {
        copy_str(entry, name);
        entry[n] = '=';
        copy_str(entry + n + 1, value);
    }
    if (old) {
        unsigned start = (unsigned)(old - process_env.data) - n - 1;
        process_env.used -= drop;
        for (unsigned i = start; i < process_env.used; i++)
            process_env.data[i] = process_env.data[i + drop];
        process_env.count--;
    }
    if (value) {
        copy_str(process_env.data + process_env.used, entry);
        process_env.used += add;
        process_env.count++;
    }
    env_index();
    return 0;
}
static inline int setenv(const char *name, const char *value, int overwrite)
{
    return value ? env_change(name, value, overwrite) : -EINVAL_;
}
static inline int unsetenv(const char *name) { return env_change(name, 0, 1); }

static inline int spawnve(const char *path, unsigned argc, char *const *argv, char *const *envp)
{
    return svc4(SYS_SPAWNVE, (uintptr_t)path, argc, (uintptr_t)argv, (uintptr_t)envp);
}
static inline int spawnve_flags(const char *path, unsigned argc, char *const *argv, char *const *envp, unsigned flags)
{
    struct spawn_attr a = {path, argc, argv, envp, flags};
    return (int)svc3(SYS_SPAWNVE_ATTR, (uintptr_t)&a, 0, 0);
}
static inline int execve(const char *path, char *const *argv, char *const *envp)
{
    unsigned argc = 0;
    while (argv[argc]) argc++;
    return svc4(SYS_EXECVE, (uintptr_t)path, argc, (uintptr_t)argv, (uintptr_t)envp);
}
