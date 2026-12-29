# Signed A/B slots: format, selection and host tests

PiOS uses the same [freestanding selector](../boot/ab.c) in two different setups:

| Setup | Where the slots live | What a boot does |
| --- | --- | --- |
| Host development | Two protected files on Linux | The USB watcher sends the selected development kernel to handset **RAM**; it does not program NOR. |
| Installed VITA IV | Two 1 MiB regions in handset NOR | The reset loader verifies the selected payload, copies it into pSRAM and starts it without a PC. See [NOR boot and updates](vita-reset.md) for the different release payload and confirmation rule. |

## Slot format

`VITA4AB1` starts a 112-byte header: 8-byte magic, little-endian 32-bit release and length, BLAKE2b-256 payload digest, then a 64-byte Monocypher EdDSA-BLAKE2b signature over the first 48 bytes. This is not the OpenSSH Ed25519 wire format. The payload follows; three 512-byte pages at the end record commit, attempt and confirmation. Erased is `ff`; a complete marker is all zero. A 1 MiB slot therefore holds at most **1,046,928 payload bytes**. The stored NOR payload is the [packed `zImage`](../tools/pack_nor.py); it is not the raw USB image. [Format constants and callbacks](../boot/ab.h).

Marker/header inspection orders candidates, but does not authorize execution. On a normal confirmed NOR boot the selector verifies the chosen manifest and hashes the exact copied payload in RAM. A newer trial is eligible only after authenticating a confirmed rollback image; it must pass its own verification before the attempt marker is written. An attempted, unconfirmed slot is skipped on the next boot. If no verified confirmed fallback is available the loader does not silently boot unsigned software.

The streaming installer validates the input before erasing, targets the other slot, programs from a second bounded pass, verifies mapped readback and writes the commit marker **last**. A partially written slot is not an installed release. These are kernel-image guarantees, not rollback of card data, settings, app packages or the loader itself.

## Test on Linux without a handset

```sh
make check-boot-ab
python3 tools/boot_ab.py --help
```

The target builds the host library and ARM selector and runs [slot/host tests](../tests/boot_ab.py), [selector differential tests](../tests/boot_mincrypto.py) and the [live updater fixture](../tests/live_update.c). Tests include torn markers, interrupted writes and fallback across 1,024 differential cases; no production key, physical USB connection or NOR dump is required. Host file replacement/`fsync` and Unicorn are not physical power-loss or timing tests.

## Optional host-slot workflow

For USB **development only**, starting with a working `build/pios.bin` and a **fresh**, private key/state directory on the host:

```sh
make boot-ab
umask 077
D=$(mktemp -d "${TMPDIR:-/tmp}/pios-host-ab.XXXXXX")
python3 tools/boot_ab.py keygen "$D/seed" "$D/pub"
python3 tools/boot_ab.py sign "$D/seed" 1 build/pios.bin "$D/base.pab"
python3 tools/boot_ab.py init "$D/slots" "$D/pub" "$D/base.pab"
python3 tools/boot_ab.py status "$D/slots" "$D/pub"
```

This is disposable local state. Use a dedicated, backed-up host key outside Git for persistent use; never copy a signing seed to a handset/card. Do not reuse a host-development key for NOR or package releases. After building a newer development kernel, sign it with a greater release and run `tools/boot_ab.py install` for the host slots. `push-pan` / `pull-pan` are an optional host-slot inbox workflow (file `/sd/update.pab`), **not** the on-device NOR updater (`update.ab`). [Host tool and CLI](../tools/boot_ab.py).

An optional [USB watcher](../tools/usb_watch.py) takes `--ab SLOTS PUBLIC_KEY` and the existing board-specific provisioning tools; it requires exclusive USB ownership. It consumes a pending attempt before loading and confirms only after the USB completion handshake reports `BT=1`. A cable failure can therefore consume an attempt. This checks startup through Bluetooth initialization, not later SSH or Desktop health. No host slot, USB kernel, test ELF or unsigned bundle should be flashed as a full device image.
