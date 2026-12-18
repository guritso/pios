/* A standalone update for the resident package manager. */
#include "pkg_cli.h"

#ifndef PKG_VERSION
#define PKG_VERSION "pkg 2 (package)"
#endif

__attribute__((noreturn)) void _start(int argc, char **argv)
{
    sys_exit(pkg_cli(argc, argv, PKG_VERSION));
}
