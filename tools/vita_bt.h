/* Native Linux L2CAP client. Included by vita.c after fail(). */
#include <bluetooth/bluetooth.h>
#include <bluetooth/l2cap.h>
#include <sodium.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <endian.h>
#include <time.h>

static unsigned char session_key[32];
static uint64_t sequence;
static char route[12];

static void derive(unsigned char *key, const char *password, const unsigned char *salt)
{
    if (!*password || crypto_pwhash(key, 32, password, strlen(password), salt,
                                  2, 64u << 20, crypto_pwhash_ALG_ARGON2ID13))
        fail("empty password or Argon2id unavailable");
}

static void init_card(const char *dir)
{
    int root = open(dir, O_DIRECTORY | O_CLOEXEC);
    if (root < 0) fail(strerror(errno));
    if (mkdirat(root, "root", 0700) && errno != EEXIST) fail(strerror(errno));
    if (mkdirat(root, "etc", 0700) && errno != EEXIST) fail(strerror(errno));
    int etc = openat(root, "etc", O_DIRECTORY | O_NOFOLLOW);
    if (etc < 0) fail(strerror(errno));
    unsigned char data[52] = "VBT2", check[32];
    randombytes_buf(data+4, 16);
    char *pass = getpass("New VITA password: ");
    if (!pass) fail("cannot read password");
    derive(data+20, pass, data+4);
    sodium_memzero(pass, strlen(pass));
    pass = getpass("Repeat password: ");
    if (!pass) fail("cannot read password");
    derive(check, pass, data+4);
    sodium_memzero(pass, strlen(pass));
    if (sodium_memcmp(check, data+20, 32)) fail("passwords differ");
    int fd = openat(etc, "vita.key", O_CREAT | O_WRONLY | O_EXCL, 0600);
    if (fd < 0) fail(strerror(errno));
    if (write(fd, data, sizeof data) != sizeof data || fsync(fd) || close(fd))
        fail("incomplete etc/vita.key");
    close(etc);
    close(root);
}

static size_t exchange(const unsigned char *buf, size_t len, unsigned char *out, size_t cap)
{
    if (send(linkfd, buf, len, MSG_NOSIGNAL) != (ssize_t)len) fail(strerror(errno));
    ssize_t n;
    do n = recv(linkfd, out, cap, MSG_TRUNC); while(n < 0 && errno == EINTR && !stopping);
    if (n <= 0 || (size_t)n > cap) fail("no valid Bluetooth reply (check password and link)");
    return n;
}

static char *bt_request(const char *cmd)
{
    unsigned char buf[256], nonce[24] = {0}, reply[256];
    char text[128];
    int len = snprintf(text, sizeof text, "%s%s", route, cmd);
    if (len <= 0 || len >= (int)sizeof text || !++sequence) fail("invalid request");
    uint64_t le = htole64(sequence);
    memcpy(nonce, &le, 8);
    memcpy(buf, nonce, 8);
    unsigned long long size;
    if (crypto_aead_xchacha20poly1305_ietf_encrypt(buf+8, &size, (void *)text, len,
        NULL, 0, NULL, nonce, session_key)) fail("encryption failed");
    size_t n = exchange(buf, size+8, reply, sizeof reply);
    nonce[8] = 1;
    if (n < 24 || memcmp(reply, nonce, 8) ||
        crypto_aead_xchacha20poly1305_ietf_decrypt((void *)response, &size, NULL,
          reply+8, n-8, NULL, 0, nonce, session_key)) fail("invalid authenticated reply");
    response[size] = 0;
    return response;
}

static void bt_login(char *pass)
{
    struct timeval timeout = {10,0};
    if (setsockopt(linkfd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout) ||
        setsockopt(linkfd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout)) fail(strerror(errno));
    unsigned char hello[80] = "VBT2", key[32];
    randombytes_buf(hello+4, 32);
    if (exchange(hello, 36, hello+36, 44) != 44 || memcmp(hello+36, "VBT2", 4))
        fail("invalid login challenge");
    derive(key, pass, hello+40);
    sodium_memzero(pass, strlen(pass));
    if (crypto_generichash(session_key, 32, hello, sizeof hello, key, 32)) fail("login failed");
    sodium_memzero(key, sizeof key);
    time_t now = time(NULL);
    struct tm local;
    if (now != (time_t)-1 && localtime_r(&now, &local)) {
        char cmd[40];
        snprintf(cmd, sizeof cmd, "@time %lld", (long long)now + local.tm_gmtoff);
        if (strcmp(bt_request(cmd), "OK")) fail("clock sync failed");
    }
    char *r = bt_request("@open");
    if (strlen(r) != 12 || strncmp(r, "tty ", 4) || strspn(r+4, hex) != 8)
        fail("private terminal unavailable");
    snprintf(route, sizeof route, "@s%.8s:", r+4);
}

static void connect_bt(const char *addr)
{
    struct sockaddr_l2 target = {.l2_family = AF_BLUETOOTH, .l2_psm = htobs(0x1003)};
    if (str2ba(addr, &target.l2_bdaddr)) fail("invalid Bluetooth address");
    char *pass = getpass("VITA password: ");
    if (!pass || !*pass) fail("password required");
    linkfd = socket(AF_BLUETOOTH, SOCK_SEQPACKET | SOCK_CLOEXEC, BTPROTO_L2CAP);
    struct bt_security sec = {.level = BT_SECURITY_LOW};
    if (linkfd < 0 || setsockopt(linkfd,SOL_BLUETOOTH,BT_SECURITY,&sec,sizeof sec) ||
        connect(linkfd,(void *)&target,sizeof target)) fail(strerror(errno));
    bt_login(pass);
}
