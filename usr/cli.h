#pragma once
#include "user.h"

#ifndef CLI_VERSION
#define CLI_VERSION "1.0.0"
#endif

static inline int cli_info(const char *name, const char *arg, const char *usage, int short_help)
{
    if (str_eq(arg, "--version") || str_eq(arg, "-V")) {
        put(name);
        put(" " CLI_VERSION);
    } else if (str_eq(arg, "--help") || (short_help && str_eq(arg, "-h"))) {
        put("Usage\n  ");
        put(usage);
        put(short_help ? "\n\n  -h, --help" : "\n\n  --help");
        put("\n  -V, --version");
    } else return 0;
    return 1;
}
