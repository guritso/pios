#pragma once
#define WOLFSSL_NO_SERVER
#define NO_OLD_TLS
#define NO_SESSION_CACHE
#define HAVE_SNI
#define HAVE_TLS_EXTENSIONS
#define HAVE_SUPPORTED_CURVES
#define HAVE_EXTENDED_MASTER
#define WOLFSSL_IP_ALT_NAME
/* Permit alternate chains to configured trust anchors (e.g. cross-signed
 * roots whose signing CA was retired). Unvalidated CA entries are never
 * added to the trust store, and the peer path must still verify. */
#define WOLFSSL_ALT_CERT_CHAINS
/* The configured CA file is the explicit trust-anchor set. Rechecking
 * a locally trusted root's own signature cannot authenticate that root.
 * wolfSSL still validates peer paths, dates, usages and hostname. */
#define WOLFSSL_CA_NO_SELF_SIG_VERIFY
#define WOLFSSL_SHA384
#define WOLFSSL_MIN_RSA_BITS 2048
#define WC_RSA_BLINDING
#define SINGLE_THREADED
#define WOLFSSL_USER_IO
#define WOLFSSL_NO_SOCK
#define WOLFSSH_USER_IO
#define WOLFSSH_SERVER
#define WOLFSSH_TERM
#define WOLFSSH_NO_RSA
#define WOLFSSH_NO_DH
#define HAVE_ED25519
#define WOLFSSL_ED25519_STREAMING_VERIFY
#define WOLFSSH_NO_CURVE25519_SHA256
#define WOLFSSH_NO_MLDSA
#define WOLFSSH_NO_MLKEM
#define WOLFSSH_NO_SHA1
#define WOLFSSH_NO_AES_CBC
#define WOLFSSH_NO_CHACHA20_POLY1305
#define WOLFSSH_NO_CLIENT
#define NO_FILESYSTEM
#define NO_DEV_RANDOM
#define NO_WRITEV
#define NO_WOLFSSL_DIR
#define NO_WOLFSSL_MEMORY
#define TIME_OVERRIDES
/* The SDK's time.h has a legacy 32-bit typedef, unlike newlib sys/types.
 * Use the latter and wolfSSL's own struct tm, avoiding the SDK declaration. */
#include <sys/types.h>
#define __TIME 1
#define HAVE_TIME_T_TYPE
#define XTIME pios_tls_time
#define XGMTIME pios_tls_gmtime
#define NO_ERROR_STRINGS
#define NO_PSK
#define NO_DH
#define NO_DSA
#define NO_SHA
#define NO_MD5
#define NO_MD4
#define NO_RC4
#define NO_RABBIT
#define NO_DES3
#define WOLFSSL_SMALL_STACK
#define WOLFSSL_SP_MATH
#define WOLFSSL_SP_SMALL
#define WOLFSSL_HAVE_SP_ECC
#define WOLFSSL_HAVE_SP_RSA
#define WOLFSSL_SP_4096
/* Server chains can use P-384/P-521 even when TLS ECDHE selects P-256. */
#define WOLFSSL_SP_384
#define WOLFSSL_SP_521
#define HAVE_ECC
#define ECC_TIMING_RESISTANT
#define HAVE_AESGCM
#define WOLFSSL_AES_COUNTER
#define WOLFSSL_AES_DIRECT
#define WOLFSSL_GENERAL_ALIGNMENT 4
#define CUSTOM_RAND_GENERATE_BLOCK pan_entropy
int pan_entropy(unsigned char *, unsigned int);
#define NO_TERMIOS
#define WOLFSSH_SHELL
int strcasecmp(const char *,const char *);
int strncasecmp(const char *,const char *, __SIZE_TYPE__);
#define WOLFSSL_WOLFSSH
#define WOLFSSL_SHA512
#define WOLFSSL_PEM_TO_DER
#define WOLFSSL_BASE64_ENCODE
char *strtok_r(char *, const char *, char **);
