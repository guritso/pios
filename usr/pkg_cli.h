/* Shared CLI for the resident bootstrap and installable pkg executable. */
#pragma once
#include "user.h"

static int pkg_queued(const char *s)
{
    const char *prefix = "queued ";
    while (*prefix) if (*s++ != *prefix++) return 0;
    return text_len(s) == 8;
}

static int pkg_help(const char *s)
{
    return str_eq(s, "-h") || str_eq(s, "--help");
}

static int pkg_cli(int argc, char **argv, const char *version)
{
    const char *verb = argc > 1 ? argv[1] : "";
    const char *name = argc > 2 ? argv[2] : "";
    int query = str_eq(verb, "-Q") || str_eq(verb, "--query") || str_eq(verb, "query");
    int remove = str_eq(verb, "-R") || str_eq(verb, "--remove") || str_eq(verb, "remove");
    int sync = str_eq(verb, "-S") || str_eq(verb, "--sync");
    int install = str_eq(verb, "install");
    int update = str_eq(verb, "update");
    int list = str_eq(verb, "-Sl") || str_eq(verb, "list") || str_eq(verb, "--list");
    if (argc == 2 && (str_eq(verb, "version") || str_eq(verb, "-V") || str_eq(verb, "--version"))) {
        put("pkg ");
        put(version);
        return 0;
    }
    int help = argc == 3 && pkg_help(name);
    if ((argc == 2 && str_eq(verb, "-Sh")) || (help && (sync || list || install || update))) {
        put("Usage: pkg -S NAME\n"
            "Install or update an app.\n"
            "  -l, --list  Show catalog\n"
            "Examples:\n"
            "  pkg -Sy  Refresh index\n"
            "  pkg -Sl 2\n"
            "  pkg -S hello");
        return 0;
    }
    if ((argc == 2 && str_eq(verb, "-Qh")) || (help && query)) {
        put("Usage: pkg -Q [NAME]\nShow installed versions.\nExample: pkg -Q pkg");
        return 0;
    }
    if ((argc == 2 && str_eq(verb, "-Rh")) || (help && remove)) {
        put("Usage: pkg -R NAME\nRemove an installed app.\nExample: pkg -R hello\n"
            "Removing a pkg update\nrestores built-in pkg.");
        return 0;
    }

    char reply[OUT_CAP];
    int rc;
    int target = argc == 3 && *name && name[0] != '-';
    if ((query && (argc == 2 || target)) || (remove && target)) {
        rc = (int)svc4(SYS_PKG, remove, (uintptr_t)name, (uintptr_t)reply, sizeof reply);
    } else {
        unsigned op;
        if (argc == 2 && str_eq(verb, "-Sy")) {
            op = NET_OP_PKG_SYNC;
            name = "";
        } else if ((list && (argc == 2 || target)) ||
            (sync && argc == 3 && (str_eq(name, "-l") || str_eq(name, "--list")))) {
            op = NET_OP_PKG_LIST;
            if (!list) name = "";
        } else if (target && (sync || install || update)) {
            op = update ? NET_OP_PKG_UPDATE : NET_OP_PKG_INSTALL;
        } else {
            put("Usage: pkg OP [NAME]\n"
                "  -Q, --query   Installed\n"
                "  -R, --remove  Remove\n"
                "  -S, --sync    Install\n"
                "  -Sl [PAGE]    Catalog\n"
                "  -V, --version\n"
                "  -h, --help\n"
                "Try pkg -Sh for examples.");
            return !(argc == 2 && pkg_help(verb));
        }
        rc = sys_net(op, name, reply, sizeof reply);
        if (sync && op == NET_OP_PKG_INSTALL && rc == -EEXIST_)
            rc = sys_net(NET_OP_PKG_UPDATE, name, reply, sizeof reply);
        if (!rc && (op != NET_OP_PKG_LIST || pkg_queued(reply))) {
            char id[9];
            if (text_len(reply) != sizeof "queued 00000000" - 1)
                rc = -EIO_;
            else {
                copy_str(id, reply + sizeof "queued " - 1);
                rc = sys_net(NET_OP_WAIT, id, reply, sizeof reply);
            }
        }
        if (!rc && op == NET_OP_PKG_LIST && !str_eq(verb, "list"))
            for (char *s = reply; *s; ++s)
                if (*s == ' ')
                    *s = '\n';
    }
    if (rc < 0) {
        if (rc == -ENODATA_) put("No index. Run pkg -Sy");
        else put_err(rc);
        return 1;
    }
    put(reply);
    return 0;
}
