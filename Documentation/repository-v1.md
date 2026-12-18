# PiOS signed static repository v1

## Publisher project brief

Build a standalone, self-hostable CLI for publishing PiOS ARM applications.
Keep signing offline. Anyone can mirror the public directory byte for byte
and serve it with a static HTTP(S) server. The publishing machine, HTTP
server, and phone's Internet gateway can all be different devices.
No PiOS checkout, package database, private key or dynamic API is required
on a mirror. A mirror uses the original publisher's public key on clients.

Provide key generation, add/replace, remove, list, verify, publish and a
development server. Use cryptographic randomness for production keys. Store
secrets outside the served directory with owner-only access. Never commit
private keys. Export the 32-byte public key in hex and as a C byte initializer.
Use one key per independent repository and ABI. Include automated tests, a
sample configuration, and deployment instructions for a plain web server.

## HTTP contract

- GET `<base>/index.bin` returns the entire signed index.
- GET `<base>/pool/<digest>.elf` returns the raw executable. The filename
  contains 64 lowercase hex characters from BLAKE2b with **32-byte output**
  on the complete ELF. Truncating BLAKE2b-512 produces a different value.
- Return 200 with exact bytes, no redirects, content transformations or
  authentication challenge. Use 404 for missing objects. Prefer HTTPS.
  Revalidate the index on each fetch. Immutable objects may be cached.
- Publish all objects first. Atomically replace the index last. Keep old
  objects available for clients using a previous index. Removing a package
  removes its entry from a new snapshot. Serialize concurrent publishes.
- The base URL contains a scheme and host, optional port and path, no final
  slash, credentials, query or fragment. Maximum 80 ASCII bytes. The current
  transport accepts `https?://[A-Za-z0-9._:/-]+`.

## Index bytes

All integers are unsigned little-endian. No implicit padding. Total length is
`16 + record_size * count + 64` bytes. Python struct formats are shown for
interoperability.

1. Header `<8sII` contains the eight ASCII bytes `PIOSIDX1`, a nonzero
   strictly increasing uint32 snapshot serial, and a uint32 count. Use
   `PIOSIDX2` when any name requires more than 12 characters.
2. Append one 64-byte record per package, sorted by ascending ASCII name.
   Exactly one version per name. Format `<13s10sxI32s4x` for v1 or
   `<61s10sxI32s4x` for v2. In v2, fields after the name move 48 bytes.
3. Append the 64-byte detached Monocypher **EdDSA with BLAKE2b** signature
   over the header and all records, exactly as served. Use
   `crypto_eddsa_key_pair`, `crypto_eddsa_sign` and `crypto_eddsa_check`
   from Monocypher 4.x. Standard Ed25519 uses a different hash and is
   incompatible. No prehash, JSON, base64, newline or signature wrapper.

| Offset in record | Bytes | Content |
| --- | ---: | --- |
| 0 | 13 | ASCII name, NUL terminated, zero filled |
| 13 | 10 | ASCII version, NUL terminated, zero filled |
| 23 | 1 | Zero |
| 24 | 4 | Exact ELF byte length, 52–2147483647 on the wire |
| 28 | 32 | Raw BLAKE2b-256 digest |
| 60 | 4 | Zeros |

Names match `[a-z][a-z0-9-]{0,11}` in v1 and
`[a-z][a-z0-9-]{0,59}` in v2. Reject system names including
`sh`, `cd`, `exit`, `help`, `run`, `export`, `unset` and entries in the target release's
`include/pios/applets.def`, except `pkg`. Ship a versioned copy of the
reserved list with the publisher. Versions match `[0-9]+[.][0-9]+[.][0-9]+`
in at most nine ASCII bytes. Extract the actual version from the ELF's
16-byte aligned, zero-padded `PIOSV:x.y.z` record. Reject ambiguous records
and mismatches. Validate ELF32 little-endian ARM ET_EXEC for the PiOS
ARM926EJ-S ABI, linked at 0x00400000. See Documentation/apps.md. Treat
executables as data throughout publication. The phone validates loading.

Reserved names for this target release

```text
bt cat cd clear cp cpu df dmesg echo env exit export file free get gsm
help jobs light logs ls lsblk mkdir mount mv net ping procs ps pwd rm
rmdir run sh shutdown start stop swapoff swapon top touch tty umount uname
unset uptime write
```

### Known-answer test

**Public test seed only. Never use for a live repository.** For the 32 seed
bytes 00 through 1f in ascending order, an empty serial-1 index produces

```text
public_key=f65333fa6303b6a23defd7de2af8aa461cb047ccbf12d4edd29ef3b1eba6706b
header=50494f53494458310100000000000000
signature=e69ed35e151fd374f0b3f25ec8002d7d7537bbde811305cbb0da9956c43d74011b701ebefa710ea21b978109db53d8a3ceea68a45e496701d9b41261d5e61909
```

Decode hex and concatenate header and signature for the 80-byte index.
Test tampering, duplicate names, invalid lengths, missing objects, serial
reuse and interrupted publication. The PiOS integration fixture lives in
tests/repository.py.

## PiOS configuration and trust

Provision `PIOS_REPO_URL` and `PIOS_REPO_KEY` in include/pios/repo.h before
building. Obtain the raw public key independently from the publisher.
`PIOS_REPO_MIN_SERIAL` sets a build-time lower bound. Empty URL selects
the original local development catalog. A configured source never falls
back to local packages on error. When SD-backed temporary storage is
mounted, the highest saved snapshot is verified again on boot. Older
serials and changed snapshots at the same serial are rejected. An attacker
who can delete the card contents can roll back to the provisioned floor.
There is no independent trusted counter, expiry, dependency solver or sandbox.

On the current Python gateway set `PIOS_HTTP_ORIGINS` to a space-separated
list of permitted HTTP(S) origins, e.g. `https://packages.example.org`,
before starting the bridge. If the variable is unset the gateway reads
`$XDG_CONFIG_HOME/pios/http-origins` (default `~/.config/pios/http-origins`).
An explicitly empty variable disables access. The list limits outbound requests.
It contains no package names or signing keys. The encrypted bridge still has
remote shell privileges. Only connect trusted bridge implementations.

```sh
pkg -Sy
pkg -Sl
pkg -Sl 2
pkg -S hello
pkg -Q hello
pkg -R hello
```

Listing uses three v1 records or two v2 records per page with a next-page
hint. It works offline with a verified index. The phone requests the object
by digest and checks length, digest, version and executable format before
publishing it. The SD-backed store under `/sd/PIOS-TMP/PKG` persists installs,
updates and removals; restored executables are checked before their first
read. The signed catalog no longer has a 128-entry or four-app cap. Available
RAM, SD space and the device-reported transfer budget still apply. The
legacy development catalog retains its 128 KiB transfer limit.

## Transport for a new gateway

Implement the authenticated PiOS link from Documentation/vita-iv.md.
Poll `@pkgpoll`. A signed-source request is `<ticket> GET <absolute-url>`
with an eight-digit lowercase hexadecimal ticket. Run a bounded GET off
the Bluetooth loop. Return `@pkg <ticket> begin <decimal-size> <digest-hex>`,
then sequential `@pkg <ticket> part <decimal-offset> <hex>` with 1–40 bytes
per message, then `@pkg <ticket> end`. Expect OK after each. Stop on error.
Send `@pkg <ticket> io-error` on transport failure. For the faster binary
protocol see Documentation/apps.md. A gateway can relay both files without
interpreting them. This is a custom application protocol over Bluetooth,
not a Bluetooth PAN or a native IP stack.
