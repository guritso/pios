#pragma once
#define WOLFCRYPT_ONLY
#define SINGLE_THREADED
#define WOLFSSL_USER_IO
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
#define NO_WOLFSSL_TIME
#define NO_ASN_TIME
#define NO_ERROR_STRINGS
#define NO_PSK
#define NO_RSA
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
#define WOLFSSL_SP_NO_3072
#define WOLFSSL_SP_NO_2048
#define WOLFSSL_SP_NO_4096
#define WOLFSSL_SP_NO_521
#define WOLFSSL_SP_NO_384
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
