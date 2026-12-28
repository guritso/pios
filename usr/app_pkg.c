/* A standalone update for the resident package manager. */
#include "pkg_cli.h"
#include "pios/bin.h"

#ifndef PKG_VERSION
#define PKG_VERSION "1.4.0"
#endif
PIOS_PACKAGE_VERSION(PKG_VERSION);

__attribute__((noreturn)) void _start(int argc, char **argv)
{
    sys_exit(pkg_cli(argc, argv, PKG_VERSION));
}
