/* wolfCrypt remains filesystem-free. Only wolfSSH sees the PiOS filesystem
 * adapter; it never uses the host's stdio or a raw FatFs volume. */
#pragma once
#include <wolfssl/wolfcrypt/types.h>
#undef NO_FILESYSTEM
#define WOLFSSH_USER_FILESYSTEM
#define WOLFSSH_SFTP
#define NO_WOLFSSH_CLIENT
#define WOLFSSH_MAX_FILENAME 160
#define WOLFSSH_MAX_SFTP_HANDLES 8
#define WOLFSSH_MAX_SFTP_READDIR 8
#define WOLFSSH_MAX_SFTP_RECV 2048
#define WOLFSSH_MAX_SFTP_RW 32768
