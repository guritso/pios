# Native HTTPS on ARM9

On a PAN build, `get https://HOST[:PORT]/PATH` connects to a server using the handset's own lwIP TCP stack and wolfSSL. The Bluetooth NAP routes IP; it does **not** terminate TLS on behalf of the VITA. The command prints up to 96 printable characters as a preview. It is not curl, wget or a binary-file downloader.

## Before the first request

1. Set the handset's [local civil clock](rtc.md) correctly with `date -s`.
2. Set the signed offset in **minutes east of UTC** in `/etc/tls/utc-offset` on a [promoted card](system-layout.md), or `/etc/tls.utc-offset` on an unmarked card. For UTC−03:00 the file contains `-180`; for UTC it contains `0`. Update it when the effective offset changes.
3. Put independently trusted **public root CA certificates** in a PEM bundle at `/etc/tls/ca.pem` on the microSD. A managed CA package from a trusted distribution is a suitable source. Do not add a site's leaf certificate just to clear an error; never put private keys in the bundle. Maintain it as trust anchors change.

```sh
get https://example.com/
```

The client requires TLS 1.2 with ECDHE and AES-128-GCM, and accepts the supported RSA or ECDSA certificate chains. It checks the chain, validity dates and DNS hostname (IP SAN for numeric IPv4); it sends SNI for a DNS name. It reads the trust file one certificate at a time instead of buffering the full bundle. A missing or invalid clock/offset, rejected trust bundle or failed peer check stops the request; there is no insecure or plaintext fallback.

Responses use HTTP/1.x framing. The parser consumes the full body even when only a preview fits. A truncated declared-length or chunked response is an error. Each request establishes a new connection. There is no redirect following, HTTP/2, TLS-1.3-only operation, upload or HTTPS speedtest here. Signed package repositories use their own [repository transport](repository-v1.md).

## Diagnostics and evidence

Check the PAN lease first, then the clock, offset, trust file and server name. `dmesg` records CA preparation and TLS-ready times. On a physical VITA IV build (`0bab92a2`, 23 December 2026), one request to example.com with 113 trust anchors recorded **635 ms** for CA preparation and **4.660 s** from stream start to TLS-ready. This is one connection including certificate work, not a throughput figure or a current-version guarantee.

[The TLS stream](../net/pan/https.c) owns the verified connection; [request handling](../net/pan/ip_requests.c) and [HTTP framing](../net/pan/https_http.h) are separate. The [ARM HTTPS test](../tests/pan_https.py) uses a local CA, server and disposable card. Network/TLS bytes are real; DNS and RTC inputs are provided by the fixture. It checks names, trust, dates, HTTP framing and alternate certificate chains without contacting a public service:

```sh
make pan-test-build
PIOS_HTTPS_BUILD=build-pan-test uv run --no-project --with unicorn --with pynacl --with pyfatfs --with 'setuptools<81' python -B tests/pan_https.py
```
