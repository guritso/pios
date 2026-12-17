#include <stdio.h>
#include <string.h>
#include "crypto/monocypher.h"
#include "pios.h"
#include "pios/fd.h"
#include "pios/storage.h"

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

static unsigned remote(const uint8_t *in, unsigned n, uint8_t *out)
{
    uint8_t nonce[24] = {0};
    char text[LINE], reply[MSG];
    if (!enabled || n <= 24 || n >= 24 + LINE)
        return 0;
    uint64_t seq;
    memcpy(&seq, in, 8);
    if (seq <= last) {
        klog("remoted", "replay", "rejected");
        return 0;
    }
    memcpy(nonce, in, 8);
    n -= 24;
    if (crypto_aead_unlock((uint8_t *)text, in + 8 + n, key, nonce, NULL, 0, in + 8, n)) {
        klog("remoted", "auth", "rejected");
        return 0;
    }
    last = seq;
    auth_rx++;
    if (platform != VITA_BOARD)
        online = 1;
    for (unsigned i = 0; i < n; i++)
        if (text[i] < 32 || text[i] > 126)
            return 0;
    text[n] = 0;
    if (!strncmp(text, "@time ", 6)) {
        strcpy(reply, sync_wall(text + 6) ? "OK" : "EINVAL");
    } else if (!strcmp(text, "@poll")) {
        strcpy(reply, tasks[TASK_NET].paused ? "" : fetch);
    } else if (!strncmp(text, "@data ", 6) && *fetch && !tasks[TASK_NET].paused) {
        if (!strncmp(fetch, "ping:", 5)) {
            char *status = ping_result[fetch_owner];
            if (!strcmp(fetch, "ping:gateway") && !strcmp(text + 6, "pong"))
                sprintf(status, "gateway pong %u ms (incl. poll)", uptime_ms - requested);
            else
                strcpy(status, text + 6);
            if (fetch_owner == TTY_LOCAL && !mute_local_ping)
                output(status);
            mute_local_ping = 0;
            strcpy(reply, "OK");
        } else {
            int rc = vfs_write_absolute("/tmp/http", text + 6);
            if (!rc)
                strcpy(reply, "OK");
            else
                strcpy(reply, errno_text(rc));
            if (fetch_owner == TTY_LOCAL)
                output(!strcmp(reply, "OK") ? text + 6 : reply);
        }
        if (!strncmp(fetch, "ping:", 5))
            klog("net", "ping",
                 !strcmp(text + 6, "pong") || !strncmp(text + 6, "Linux ICMP: OK ", 15) ? "reply"
                                                                                        : "failed");
        else
            klog("net", "fetch",
                 !strcmp(text + 6, "EHOSTUNREACH") ? "EHOSTUNREACH"
                 : !strcmp(text + 6, "EACCES")     ? "EACCES"
                                                   : reply);
        fetch[0] = 0;
    } else {
        shell_submit(TTY_REMOTE, text, reply);
    }
    nonce[8] = 1;
    memcpy(out, in, 8);
    n = strlen(reply);
    crypto_aead_lock(out + 8, out + 8 + n, key, nonce, NULL, 0, (uint8_t *)reply, n);
    return n + 24;
}

// One outstanding request per peer. The Bluetooth handler only copies bytes.
// A full transmit queue retries the encrypted reply without rerunning the command.
static uint8_t packet[LINE + 24], response[MSG + 24];
static unsigned pending, sending;

__attribute__((noinline, used)) void remote_enqueue(const uint8_t *data, unsigned len)
{
    if (!pending && !sending && len > 24 && len < sizeof packet) {
        memcpy(packet, data, len);
        pending = len;
    }
}

void remoted(void)
{
    if (!online && platform == VITA_BOARD) {
        pending = sending = 0;
        return;
    }
    if (pending) {
        sending = remote(packet, pending, response);
        pending = 0;
    }
    if (sending && remote_send(response, sending)) {
        auth_tx++;
        sending = 0;
    }
}
