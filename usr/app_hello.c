/* A separate PiOS userspace executable, distributed by the local demo catalog. */
#include "cli.h"
#include "pios/bin.h"
PIOS_PACKAGE_VERSION(CLI_VERSION);

#ifndef HELLO_TEXT
#define HELLO_TEXT "Hello from /bin/hello!\n"
#endif
static const char text[] = HELLO_TEXT;
__attribute__((noreturn)) void _start(int argc, char **argv)
{
    if (argc == 2 && cli_info("hello", argv[1], "hello\nPrint a greeting.", 1))
        sys_exit(0);
    int n = sys_write(1, text, sizeof text - 1);
    sys_exit(n != sizeof text - 1);
}
