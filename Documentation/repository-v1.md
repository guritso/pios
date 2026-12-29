# Signed repository format

A mirror serves static bytes; it needs neither signing keys nor a running PiOS instance. This is the contract implemented by [net/repository.c](../net/repository.c) and [the package receiver](../net/package.c). For handset commands and persistent storage see [pkg](pkg.md).

## What to serve

| Request relative to the base URL | Contents |
| --- | --- |
| `index.bin` | One complete signed index. Publish this last, by atomic replacement. |
| `pool/<digest>.elf` | An application's exact ELF bytes. |
| `pool/<digest>.pab` | For the reserved-purpose **kernel** record: an independently signed A/B image, not an ELF. See [NOR updates](vita-reset.md). |

The digest in the name is 64 lowercase hex characters: BLAKE2b with **32-byte output** over the entire object, not a truncation of BLAKE2b-512. Publish objects first, serialize index publication, and retain objects referenced by older indexes. Return HTTP 200 with the unmodified bytes; do not use redirects, login pages or transparent compression. Use a new serial for changed content; remove a name by publishing a new index without it.

**Transport:** the native [PAN repository client](../net/pan/pan_repo.c) fetches `http://host[:port][/path]`; it does not use the general HTTPS client. The signature authenticates content, not the server's identity or the privacy of requests. A different legacy Python gateway can relay HTTP(S) for approved origins using [http_bytes.py](../tools/http_bytes.py) (`PIOS_HTTP_ORIGINS`). Its link protocol and unsigned [fixture catalog](../tools/packages.py) are not requirements for normal PAN.

## Index bytes

All integers are unsigned little-endian. No implicit padding. Total size is **16 + count × stride + 64**.

| Part | Binary layout (Python struct notation) |
| --- | --- |
| Header, 16 bytes | `<8sII`: ASCII `PIOSIDX1` or `PIOSIDX2`, nonzero serial, record count. |
| V1 record, 64 bytes | `<13s10sxI32s4x`: name, version, zero, object byte length, raw digest, four zeros. |
| V2 record, 112 bytes | `<61s10sxI32s4x`: same fields; the longer name moves subsequent fields by 48 bytes. |
| Signature, 64 bytes | Detached Monocypher EdDSA **with BLAKE2b** over header and records. Use the matching Monocypher API (`crypto_eddsa_sign` / `crypto_eddsa_check`); standard Ed25519 signatures are not interchangeable. |

Sort records by ASCII name in strict ascending order. Each string is nonempty, NUL-terminated and zero-padded. Names start with `a`–`z`, then use lowercase letters, digits or hyphens; up to 12 characters for v1 or 60 for v2. Do not publish a name reserved by [bin_reserved](../fs/bin.c) for the target configuration; `pkg` is the supported manager override. `coreutils` may supply the explicit [utility aliases](../include/pios/coreutils.def) without registering those names separately.

Versions are three decimal components separated by periods, at most nine characters. For an application, the 16-byte aligned `PIOSV:x.y.z` record in the ELF must agree; see [the app ABI](apps.md). The length field is 52 through 2,147,483,647 on the wire, **not** a device transfer promise. Available RAM, media space and the staging budget constrain apps; the [NOR slot and release-ID rules](vita-reset.md) constrain kernel packages.

## Trust and compatibility

Provision the URL, independent trusted public key and serial floor in [include/pios/repo.h](../include/pios/repo.h). The built-in URL is a LAN example, not a public package service. Use one independent signing identity per repository/ABI. Keep signing seeds outside the source and served directory. A mirror or card URL override is not a new trust anchor. An empty build-time URL selects development mode; a failing signed source does not downgrade to unsigned packages.

The phone verifies the index before using it. It rejects older serials and changed bytes at the same serial. With the persistent store it revalidates stored snapshots on boot; if an entire card is removed/replaced there is no hardware monotonic counter beyond the compiled floor. The shipped rotation policy accepts **new** snapshots at serial 120+ under the active key. The retired key is restricted to qualifying **stored** pre-120 snapshots for that key/floor pairing. The index does not sandbox apps or resolve dependencies.

## Interoperability vector

Public test seed only: bytes `00` through `1f` in ascending order. An empty serial-1 v1 index is the following header concatenated with the signature, decoded from hex (80 bytes in total). Never use the test seed for publication.

```text
public_key=f65333fa6303b6a23defd7de2af8aa461cb047ccbf12d4edd29ef3b1eba6706b
header=50494f53494458310100000000000000
signature=e69ed35e151fd374f0b3f25ec8002d7d7537bbde811305cbb0da9956c43d74011b701ebefa710ea21b978109db53d8a3ceea68a45e496701d9b41261d5e61909
```

[Signed bridge fixture](../tests/repository.py) · [Native PAN streaming test](../tests/pan_repo_stream.py) · [Bulk app upgrades](../tests/pkg_upgrade.py) · [Live kernel update fixture](../tests/live_update.c)
