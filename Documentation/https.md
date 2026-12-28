# Native HTTPS client

PiOS PAN's `get` accepts `https://HOST[:PORT]/PATH` in addition to the
existing HTTP URL. TLS runs on ARM9 through the pinned wolfSSL release and
raw lwIP TCP; no Linux/Android application proxy terminates TLS on PiOS's
behalf. Bluetooth tethering supplies only IP routing and DNS.

## Trust and local clock

Put **public, independently trusted root CA certificates** in PEM format at
`/etc/tls/ca.pem` on the microSD (`/sd/etc/tls/ca.pem`). Do not copy website
leaf certificates as trust anchors or any private key. A PEM bundle can
contain multiple anchors; the implementation reads one certificate at a time
rather than allocating the entire PEM file in RAM. Unsupported or malformed
roots cause the configured bundle to be rejected, not silently bypassed.
Trust only CA material from a distribution's managed certificate package or
another independently authenticated source. Maintain this file as roots rotate.

The RTC represents **local civil time**, so configure signed minutes east
of UTC in `/etc/tls/utc-offset` after [system-layout promotion](system-layout.md),
or `/etc/tls.utc-offset` on an unmarked card (e.g. `-180` for UTC−03:00, `0` for UTC).
Set the device clock correctly with `date -s` first. Update the offset when
the local timezone/DST changes. Missing/invalid clock or offset prevents TLS
instead of disabling validation. The conversion uses a checked 64-bit epoch
and tests both certificate validity dates. There is no unauthenticated NTP
bootstrap or insecure fallback.

```
get https://example.com/
```

The client negotiates TLS 1.2 with ephemeral elliptic-curve key agreement,
AES-128-GCM and RSA or ECDSA certificate signatures (P-256, P-384 and P-521); it verifies the chain,
validity, hostname (IP SAN for numeric IPv4 addresses), and uses DNS SNI.
When a server supplies a cross-signed root whose signing CA is no longer trusted,
the client can terminate the chain at a matching locally trusted anchor; an
unverified CA is not added to the trust store. No HTTP request is transmitted
until peer verification succeeds. The configured local CA bundle is the
explicit trust policy: wolfSSL's upstream
`WOLFSSL_CA_NO_SELF_SIG_VERIFY` omits a redundant root self-signature
check when the loaded root has no AKID. Remote chain signatures,
key constraints, validity and identity are still verified; arbitrary
peer-provided roots are not accepted. Cryptographic objects are built
with `-O2` for ARM9 and preserve the existing service slice boundaries.
`dmesg` records CA-load duration and elapsed time to TLS ready.
Older TLS,
plain HTTP fallback, and trust-all verification are not supported. TLS 1.3
only servers, unsupported algorithms, redirects, HTTP/2, HTTPS package
mirrors, HTTPS speedtest and file upload are not implemented by this command.
The body preview remains at most 96 printable characters, but the complete
HTTP response is framed and consumed; Content-Length/chunked truncation and
unauthenticated close of a close-delimited response are errors. This is not
yet a full file downloader and does not pretend to save binary data.

The reusable internal `net/pan/https.h` TLS stream owns encrypted transport,
verification and connection lifecycle independently of HTTP parsing. A future
file-transfer client can consume it without carrying an entire file in RAM.
TLS handshakes use the existing sliced crypto worker. Only competing new
SSH handshakes wait while it retains that worker; established SSH and SFTP
sessions continue to be polled.

## Verification

`tests/pan_https.py` creates a disposable FAT image, local CA and TLS server,
and runs the actual ARM firmware (`PAN_TEST=1`) through the existing virtual
PAN gateway. The RTC and DNS fixture values are injected; TLS handshakes,
certificate verification, HTTP and socket traffic are real. The test covers
trusted certificates, wrong names and IP SANs, wrong CAs, expired leaves and
intermediates, repeated requests, chunked HTTP, and alternate chains (including
a cross-signed P-384 root with an ECDSA TLS endpoint). A substituted CA with
the same name but a different key must fail. Set `PIOS_HTTPS_CA_BUNDLE` to a public PEM root
bundle to additionally test its loading and sampled RAM use. No physical
phone or public server is used by the fixture.

### Physical performance (Vita IV, 2026-12-23)

With the same public 113-root PEM bundle (172240 bytes) and
`get https://example.com/`, the original release took 50.803 s wall time
including SSH login. The optimized build (0bab92a2, 735636 bytes) booted
at 01:16:27 BRT and returned the same HTML preview at 01:23:36 with exit 0
in 6.248 s wall time (8.13x faster). Its own timestamps show CA preparation
635 ms and TLS ready 4660 ms from stream start. These are single physical
measurements, not a throughput benchmark. The ARM fixture with the same
public roots and an independent test CA completed in 6050 simulated ms,
and rejected a self-issued same-subject/different-key peer root without AKID.
The SSH/SFTP regression passed concurrent PTY, exact downloads and SCP,
resume, upload round-trip, ownership cleanup on PAN reconnect, and rejection
without modification of a divergent FAT. TLS connection reuse remains a
separate task; each GET still opens and closes its own TLS transport.
