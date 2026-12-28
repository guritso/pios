#include <stdio.h>
#include "pios/proc.h"
#include <string.h>
#include "crypto/monocypher.h"
#include "pios.h"
#include "pios/net.h"
#include "pios/pkg.h"
#include "pios/bin.h"
#include "net/bluetooth/channel.h"
#ifdef __arm__
#include "syscode.h"
#endif
#include "pios/fd.h"
#include "pios/storage.h"
#include "pios/sysconfig.h"

/* One USB-provisioned key per boot. The counter survives L2CAP reconnects.
 * Nonce = LE64(sequence) || direction || zeroes. */
static uint8_t key[32];
static uint64_t last;
static int enabled;
unsigned auth_rx, auth_tx;

__attribute__((noinline, used)) void remote_init(const uint8_t *secret)
{
    if (enabled)
        return;
    memcpy(key, secret, 32);
    enabled = 1;
}

#ifdef __arm__
/* VBT2: card record = magic, Argon2id salt, password-derived key.
 * Bind the existing AEAD transport to both random challenges and a
 * boot-local connection number. Never reuse a key after an ACL drop. */
static uint8_t record[52], boot_id[16];
static uint64_t connection;
static int direct;

int direct_login(void) { return direct; }

__attribute__((noinline,used)) int remote_direct(const uint8_t *seed)
{
    if (enabled || direct) return 0;
    fs_init();
    FIL f;
    UINT n = 0;
    const struct sysconfig *paths = sysconfig_read();
    FRESULT rc = paths ? f_open(&f, paths->remote, FA_READ) : FR_DISK_ERR;
    if (!rc) {
        if (f_size(&f) == sizeof record) rc = f_read(&f, record, sizeof record, &n);
        if (f_close(&f)) rc = FR_DISK_ERR;
    }
    FILINFO info;
    if (rc || n != sizeof record || memcmp(record,"VBT2",4) ||
        !memcmp(record+20,(uint8_t[32]){0},32) ||
        f_stat("1:/root",&info) || !(info.fattrib & AM_DIR)) {
        crypto_wipe(record,sizeof record);
        klog("remoted","check card layout, VBT2 key and /root","login disabled");
        return 0;
    }
    memcpy(boot_id, seed, sizeof boot_id);
    return direct = 1;
}

static unsigned challenge(const uint8_t *in, unsigned n, uint8_t *out)
{
    if (n != 36 || memcmp(in,"VBT2",4) || connection == UINT64_MAX) return 0;
    uint8_t transcript[80];
    ++connection;
    memcpy(out,record,20);
    memcpy(out+20,boot_id,16);
    memcpy(out+36,&connection,8);
    memcpy(transcript,in,36);
    memcpy(transcript+36,out,44);
    crypto_blake2b_keyed(key,32,record+20,32,transcript,sizeof transcript);
    enabled = 1;
    last = 0;
    return 44;
}
#endif

/* "@s" + eight hex digits + ":" routes an unchanged 111-byte shell line. */
enum { RX_WINDOW = 32, ROUTE = 11, WIRE_LINE = PKG_FRAGMENT + 8 };

#ifdef __arm__
static void routed(const char *text, char *reply)
{
    unsigned id = 0;
    if (strlen(text) < ROUTE + 1 || text[10] != ':') goto invalid;
    for (unsigned i = 2; i < 10; i++) {
        unsigned c = (unsigned char)text[i];
        if (c >= '0' && c <= '9') c -= '0';
        else if (c >= 'a' && c <= 'f') c -= 'a' - 10;
        else goto invalid;
        id = (id << 4) | c;
    }
    int tty = tty_session_lookup(id);
    if (tty < 0) { strcpy(reply, "ENOTCONN: terminal closed"); return; }
    text += ROUTE;
    if (!strcmp(text, "@close")) {
        tty_session_close(tty);
        strcpy(reply, "OK");
    } else if (!strncmp(text, "@pty ", 5) || !strncmp(text, "@io", 3)) {
        tty_master(tty, text, reply);
    } else if (!strcmp(text, "@drain")) {
        tty_drain(tty, reply, 1);
    } else if (!strncmp(text, "@wait ", 6) || !strncmp(text, "@intr ", 6) || !strncmp(text, "@stop ", 6)) {
        tty_foreground(tty, text + 6, text[1] == 's' ? 2 : text[1] == 'i', reply);
    } else if (*text == '@') {
        goto invalid;
    } else {
        shell_service(tty, text, reply);
    }
    return;
invalid:
    strcpy(reply, "EINVAL");
}
#endif

/* Count only contiguous authenticated payload. No FAT, ELF or heap activity. */
static unsigned bench_bytes, decrypt_ms;
static unsigned stamp(void)
{
#ifdef __arm__
    if (platform == VITA_BOARD) return sys_timer_ms();
#endif
    return 0;
}

static unsigned remote(const uint8_t *in, unsigned n, uint8_t *out)
{
    uint8_t nonce[24] = {0};
    char text[WIRE_LINE], reply[MSG];
#ifdef __arm__
    if (direct && !enabled) return challenge(in,n,out);
#endif
    if (!enabled || n <= 24 || n >= 24 + WIRE_LINE)
        return 0;
    uint64_t seq;
    memcpy(&seq, in, 8);
    if (seq <= last) {
        klog("remoted", "replay", "rejected");
        return 0;
    }
    memcpy(nonce, in, 8);
    n -= 24;
    unsigned began = stamp();
    if (crypto_aead_unlock((uint8_t *)text, in + 8 + n, key, nonce, NULL, 0, in + 8, n)) {
        klog("remoted", "auth", "rejected");
        return 0;
    }
    unsigned cost = stamp() - began;
    last = seq;
    auth_rx++;
#ifdef __arm__
    if (platform == VITA_BOARD) channel_authenticated();
#endif
    if (platform != VITA_BOARD)
        online = 1;
    if ((text[0] == 2 || text[0] == 3) && n >= 8) {
        uint32_t offset;
        memcpy(&offset, text + 1, sizeof offset);
        if (!offset) bench_bytes = decrypt_ms = 0;
        if (offset == bench_bytes && bench_bytes <= UINT32_MAX - n) {
            bench_bytes += n - 7;
            decrypt_ms += cost;
        }
        if (text[0] == 2) return 0;
        snprintf(reply, MSG, "rx %u %u", bench_bytes, decrypt_ms);
        goto respond;
    }
    /* Binary package: ACK flag, LE32 ticket, LE16 (0/1) or LE32 (4/5)
     * offset. Wide offsets trade two data bytes for the same frame size. */
    if ((text[0] == 0 || text[0] == 1 || text[0] == 4 || text[0] == 5) &&
        n > (text[0] & 4 ? 9u : 7u) && n <= 7 + PKG_FRAGMENT) {
        uint32_t ticket;
        uint32_t offset = 0;
        unsigned wide = (text[0] & 4) != 0, prefix = wide ? 9 : 7;
        memcpy(&ticket, text + 1, sizeof ticket);
        memcpy(&offset, text + 5, wide ? 4 : 2);
        net_fragment(ticket, offset, (uint8_t *)text + prefix, n - prefix, reply);
        if (!(text[0] & 1)) return 0;
        goto respond;
    }
    if (n >= LINE + ROUTE) return 0;
    for (unsigned i = 0; i < n; i++)
        if (text[i] < 32 || text[i] > 126)
            return 0;
    text[n] = 0;
    if (n >= LINE && strncmp(text, "@s", 2)) {
        strcpy(reply, "EINVAL");
#ifdef __arm__
    } else if (!strncmp(text, "@incident ", 10)) {
        channel_incident(text + 10, reply);
    } else if (!strcmp(text, "@btinfo")) {
        channel_report(reply);
    } else if (!strcmp(text, "@pkgmax")) {
        snprintf(reply, MSG, "%u off32", repo_limit());
    } else if (!strcmp(text, "@burst")) {
        snprintf(reply, MSG, "%u %u", RX_WINDOW, PKG_FRAGMENT);
    } else if (!strcmp(text, "@features")) {
        strcpy(reply, "pipeline-v1");
    } else if (!strcmp(text, "@next")) {
        net_next(reply);
    } else if (!strcmp(text, "@window")) {
        strcpy(reply, "4"); /* Legacy bridges negotiate @window only. */
    } else if (!strcmp(text, "@open")) {
        int pid = tty_session_open();
        if (pid > 0) snprintf(reply, MSG, "tty %08x", (unsigned)pid);
        else strcpy(reply, errno_text(pid));
    } else if (!strcmp(text, "@reset-ttys")) {
        tty_sessions_reset();
        strcpy(reply, "OK");
    } else if (!strncmp(text, "@s", 2) && strncmp(text, "@stop ", 6)) {
        routed(text, reply);
#endif
    } else if (!strncmp(text, "@time ", 6)) {
        strcpy(reply, sync_wall(text + 6) ? "OK" : "EINVAL");
    } else if (!strcmp(text, "@poll")) {
        net_poll(reply, 0);
    } else if (!strcmp(text, "@pkgpoll")) {
        net_poll(reply, 1);
    } else if (!strncmp(text, "@pkg ", 5)) {
        net_complete(text + 5, reply, 1);
    } else if (!strncmp(text, "@data ", 6)) {
        net_complete(text + 6, reply, 0);
#ifdef __arm__
    } else if (!strcmp(text, "@drain")) {
        tty_drain(TTY_REMOTE, reply, 1);
    } else if (!strncmp(text, "@wait ", 6) || !strncmp(text, "@intr ", 6) || !strncmp(text, "@stop ", 6)) {
        tty_foreground(TTY_REMOTE, text + 6, text[1] == 's' ? 2 : text[1] == 'i', reply);
#endif
    } else if (*text == '@') {
        strcpy(reply, "EINVAL");
    } else {
        shell_submit(TTY_REMOTE, text, reply);
    }
respond:
    nonce[8] = 1;
    memcpy(out, in, 8);
    n = strlen(reply);
    crypto_aead_lock(out + 8, out + 8 + n, key, nonce, NULL, 0, (uint8_t *)reply, n);
    return n + 24;
}

/* L2CAP preserves order. Only copy in the radio handler. Process one
 * command per scheduler pass and retry a blocked reply without re-execution. */
static struct {
    uint8_t data[WIRE_LINE + 24];
    unsigned len;
} inbox[RX_WINDOW];
static uint8_t response[MSG + 24];
static unsigned head, pending, sending;

__attribute__((noinline, used)) void remote_enqueue(const uint8_t *data, unsigned len)
{
    if (len <= 24 || len >= sizeof inbox[0].data)
        return;
    if (pending == RX_WINDOW) {
        klog("remoted", "inbox", "ENOBUFS");
        return;
    }
    unsigned slot = (head + pending) % RX_WINDOW;
    memcpy(inbox[slot].data, data, len);
    inbox[slot].len = len;
    pending++;
}

void remoted(void)
{
    if (!online && platform == VITA_BOARD) {
#ifdef __arm__
        if (direct && enabled) {
            enabled = 0;
            crypto_wipe(key,sizeof key);
            tty_sessions_reset();
        }
#endif
        head = pending = sending = 0;
        return;
    }
    if (!sending && pending) {
        sending = remote(inbox[head].data, inbox[head].len, response);
        head = (head + 1) % RX_WINDOW;
        pending--;
    }
    if (sending && remote_send(response, sending)) {
        auth_tx++;
        sending = 0;
    }
}
