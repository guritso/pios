/* Optional manual verification of the 24 KiB calibration pattern. */
#include "cli.h"
#include "pios/bin.h"
PIOS_PACKAGE_VERSION(CLI_VERSION);

__attribute__((noreturn)) void _start(int argc, char **argv)
{
    if (argc == 2 && cli_info("linkdata", argv[1], "linkdata\nCheck calibration bytes.", 1))
        sys_exit(0);
    unsigned char buf[256];
    int fd = sys_open("/bin/linkdata", O_RDONLY);
    int ok = fd >= 0 && sys_lseek(fd, 8192, SEEK_SET_) == 8192;
    for (unsigned block = 0; ok && block < 96; ++block) {
        ok = sys_read(fd, buf, sizeof buf) == sizeof buf;
        for (unsigned i = 0; ok && i < sizeof buf; ++i)
            ok = buf[i] == (unsigned char)(i + block);
    }
    if (fd >= 0) sys_close(fd);
    put(ok ? "Pattern OK (24576 bytes)" : "Pattern check failed");
    sys_exit(!ok);
}
