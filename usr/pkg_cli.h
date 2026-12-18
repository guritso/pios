/* Shared CLI for the resident bootstrap and installable pkg executable. */
#pragma once
#include "user.h"

static int pkg_cli(int argc, char **argv, const char *version)
{
    const char *verb = argc > 1 ? argv[1] : "";
    unsigned op;
    if (str_eq(verb, "version") && argc == 2) {
        put(version);
        return 0;
    }
    if (str_eq(verb, "list") && argc == 2)
        op = NET_OP_PKG_LIST;
    else if (str_eq(verb, "install") && argc == 3)
        op = NET_OP_PKG_INSTALL;
    else if (str_eq(verb, "update") && argc == 3)
        op = NET_OP_PKG_UPDATE;
    else {
        put("pkg list | install NAME | update NAME | version");
        return 1;
    }
    char reply[OUT_CAP];
    int rc = sys_net(op, argc == 3 ? argv[2] : "", reply, sizeof reply);
    if (!rc) {
        char id[9];
        if (text_len(reply) != sizeof "queued 00000000" - 1)
            rc = -EIO_;
        else {
            copy_str(id, reply + sizeof "queued " - 1);
            rc = sys_net(NET_OP_WAIT, id, reply, sizeof reply);
        }
    }
    if (rc < 0) {
        put_err(rc);
        return 1;
    }
    put(reply);
    return 0;
}
