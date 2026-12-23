#pragma once
#include <stdint.h>
/* One native, authenticated TLS stream. All calls run in PAN's owner task.
 * start returns 0 or a negative errno, status: 0 connecting, 1 ready, <0 failed.
 * Reads/writes return byte counts, -EAGAIN, or an error. A zero read means
 * authenticated TLS close_notify, never an unverified TCP EOF.
 * A cancelled worker may retain its stack briefly; poll drains it before reuse. */
int tls_stream_start(const char *host, uint16_t port);
void tls_stream_poll(int up);
int tls_stream_status(void);
int tls_stream_read(void *out, unsigned len);
int tls_stream_write(const void *data, unsigned len);
const char *tls_stream_error(void);
void tls_stream_close(void);
int https_worker_busy(void);
int ssh_handshake_busy(void);
