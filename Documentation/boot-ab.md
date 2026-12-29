# VITA IV signed A/B development boot

This opt-in backend keeps two slots on the host filesystem. USB loads
the selected PAN kernel into VITA RAM using the existing FDL and host
provisioning path. Leave the normal USB service unchanged for ordinary
development. No tool in this flow programs the handset NOR.

## Checking the physical NOR build without installing anything

`make vita-kernel` checks the actual payload size before any signing or
installation. One 1 MiB slot must hold the 112-byte signed header and three
512-byte durable marker pages, leaving **1,046,928 bytes** for the kernel.
The build prints the exact size and remaining margin; an oversized build
fails without accessing keys, the handset or the SD card.

`make check-nor-builtins` verifies that the produced kernel contains the
exact runnable bytes of both embedded recovery programs, boots their real
terminal entry points in ARM emulation and tests nested shell profiles.
Only those two user ELFs use Clang `-Oz`; standalone repository payloads,
kernel/network/crypto flags, firmware layout and board data are unmodified.
There is no decompressor, extra scratch buffer or new boot step.
`tests/nor_builtin.py --compare OTHER_BUILD BUILD` additionally compares
the provisioned board bytes and both user programs' writable data/BSS
against a matched reference build (e.g. built with `BUILTIN_OPT=-Os`).

## Build and prepare a known working baseline

Run from the PiOS checkout. Keep the release signing seed on the signing
machine, outside the repository, SD card, and slots. Back it up privately.
Use a dedicated release key. The loader needs only the public key.
Supply a known working PAN image as build/pios.bin. The initial release
is explicitly trusted by the operator as the rollback target.

```sh
make boot-ab check-boot-ab
D="$HOME/.local/state/pios/ab"
mkdir -m 700 -p "$D"
python3 tools/boot_ab.py keygen "$D/seed" "$D/pub"
python3 tools/boot_ab.py sign "$D/seed" 1 build/pios.bin "$D/base.pab"
python3 tools/boot_ab.py init "$D/slots" "$D/pub" "$D/base.pab"
```

After building a new kernel, sign with a strictly higher release number.
Use one of the following installation paths for that release.

```sh
python3 tools/boot_ab.py sign "$D/seed" 2 build/pios.bin "$D/new.pab"
```

### Local installation for USB delivery

```sh
python3 tools/boot_ab.py install "$D/slots" "$D/pub" "$D/new.pab"
```

### Bluetooth PAN staging

Use an OpenSSH alias pointing directly to the VITA with pinned host key
and public-key login. The device needs a healthy microSD and enough free
space. Install the verifier once from a trusted machine. Rebuild it when
rotating the public key. Check that the destination is free first.

```sh
make ab-verifier AB_PUBLIC="$D/pub"
sftp -b - vita <<'SFTP'
put build/abverify.elf /sd/abverify
SFTP
python3 tools/boot_ab.py push-pan vita "$D/new.pab"
```

The sender uploads to a temporary name, then uses PiOS mv to publish
/sd/update.pab without replacing an existing file. The ARM verifier reads
the inbox in blocks of at most 2048 bytes. Failed verification leaves the
inbox for inspection. Move an old inbox aside before another submission.
The verifier is an SD application and is not a hardware trust anchor.

On the USB loader machine, import the inbox. This also works when the
publisher and USB loader are different machines. The loader revalidates
the bytes with its own trusted public key before committing the slot.

```sh
python3 tools/boot_ab.py pull-pan "$D/slots" "$D/pub" vita
python3 tools/boot_ab.py status "$D/slots" "$D/pub"
```

### Boot and recovery

With the device disconnected, run the A/B watcher instead of the existing
watcher. Restore the default service after stopping the foreground watcher.
Both modes require the existing board backup, FDL, servidor and fphelper.
A/B assumes existing PAN credentials and skips pending setup records.

```sh
systemctl --user stop pios-usb
uv run --offline --no-project --python /usr/bin/python3 --with unicorn --with pynacl \
  python -u -B tools/usb_watch.py "$HOME/.local/libexec/pi-os/fphelper" \
  --backup backup --bin "$HOME/VITA-IV/projetos/02-monitor-pc/bin" \
  --ab "$D/slots" "$D/pub"
# After Ctrl+C
systemctl --user start pios-usb
```

Connect powered off holding 1. The trial is consumed before invoking
the loader, so even a cable failure can consume it. Only the existing
USB completion message with BT=1 confirms a trial. This covers startup
through Bluetooth initialization, not later failures of SSH, desktop,
or storage. Without confirmation the next USB attempt selects the last
verified good release. The user may need to power-cycle and reconnect.
A failed release can be submitted again. If both slots are bad, use
the normal RAM queue with a known working image. No automatic unsigned
fallback occurs inside A/B mode.

## Format and limits

Slot size is 1 MiB in the host backend. The first 48 bytes contain
ASCII VITA4AB1, little-endian uint32 release and byte length and
BLAKE2b-256 of the payload. The next 64 bytes are Monocypher
EdDSA-BLAKE2b over those 48 bytes. This is distinct from OpenSSH
Ed25519. The raw kernel follows, padded with FF up to three 512-byte
marker pages at the end. Maximum payload is 1,046,928 bytes.
Commit, attempted and confirmed markers transition from FF to 00.
The host publishes whole files using fsync and atomic replacement.
Partial markers are tested as synthetic storage faults. The markers
are local state, not signed anti-replay counters. Protect the host
directory and public key from untrusted modification.

boot/ab.c is the shared freestanding selector. build/ab-arm.elf is a
test harness entry with a C calling convention, not a reset image.
The separate [SC6531E reset build](vita-reset.md) is for offline testing.
Do not flash the ELF, slot, bundle or USB pios.bin to the device.

## Mapped slot backend

The freestanding interface in boot/ab.h assumes two disjoint, equal-sized
mapped NOR regions and a trusted public key. The platform owns the erase
and program operations, synchronization and cache invalidation. It must
split writes at physical page boundaries and keep the loader and source
buffer outside the erase range. It must prohibit updates while running
a trial and supply the running slot and version from a trusted handoff.

* ab_install requires a confirmed baseline and a newer signed release.
  It verifies the input, erases and checks the other slot, programs the
  bundle, verifies mapped readback and writes the commit marker last.
* ab_load copies the payload into bounded RAM, verifies its digest and
  records an attempt before returning the chosen slot and release number.
  The board must transfer control only on success. A reset before confirmation
  selects the prior confirmed release.
* ab_confirm accepts only a matching attempted slot. The platform decides
  when health checks have passed.

The host test injects torn payload and marker writes into memory arrays.
ARM compilation includes these entry points. The Unicorn selector test
covers slot choice. See boot/vita/nor.c for the experimental SC6531E backend.

### Streaming installation and USB ownership

ab_install_stream reads a seekable signed bundle through an exact-read
callback with a maximum request of 512 bytes. It verifies the signed header
and payload before erase, then programs from a second pass with the original
header pinned. Mapped readback must verify before commit. The page buffer,
header, digest and hash context are separate from the signature verifier's
stack. ab_install is a wrapper for a contiguous input image. This code still
requires board erase and program callbacks. The physical PAN verifier uses
its own read-only implementation.

The USB A/B loader takes the exclusive USB monitor lock before consuming
the trial. Connecting a powered-off phone, including shutting down with
the cable attached, can trigger USB enumeration. Check for the legacy
pi-os-usb-watch.service before a manual trial. Do not run both watchers.
A normal pios-usb.service using --image bypasses host slot selection.

### VITA reset and authentication

The reset stub enables upper IRAM before copying the cold routine. The
routine sets up ADI and the first NOR chip boundary before remapping. It
drains writes and invalidates the instruction cache after copying the RAM
stage. Instruction caching then accelerates verification while data accesses
to the memory-mapped NOR remain uncached.

ab_load_boot returns the authenticated confirmed bank alongside the selected
bank. It first snapshots bounded, untrusted headers and marker pages to order
candidates. It verifies the selected signed manifest and BLAKE2b digest of
the exact copied RAM payload. A bad confirmed candidate falls back to the
other confirmed candidate. The normal confirmed boot requires one signature
and one payload hash; it does not pre-hash the NOR source or the unused bank.
A newer pending release is eligible only after authenticating a confirmed
rollback image. Its own signed header and RAM hash must pass before the trial
marker is written. If trial verification or marking fails, recopy and hash
the confirmed image against its pinned authenticated manifest. A failed
watchdog setup forces a fresh inspection of the changed marker. Installer
and confirmation policies still perform complete verification; no crypto
primitive, signed data, marker or rollback guarantee is removed.

`make check-boot-ab` includes a test-only eager verification oracle and 1,024
differential cases for forged or corrupt headers/payloads, torn markers,
same/reversed releases, small/unaligned RAM and program failure. The test
counts actual signature and hash calls through linker wrappers.

On the VITA, an instrumented RAM handoff reported the write-buffer drain
and I-cache invalidation, then stopped before the marker following
`mcr p15,0,r0,c7,c5,4`. The ARM emulator accepted this instruction.
The revised handoff branches directly after invalidation. A RAM-loaded
bootstrap with that change, instruction caching and single inspection
started the installed signed A kernel and displayed the terminal without
a card. This test used FDL1, so independent startup requires a separate
battery-only check. The trace localizes the stop without proving a specific
exception type.

After installation of loader f4872c2, two full readbacks matched the
candidate. The owner confirmed independent battery-only startup without
USB or microSD on the VITA IV. This verified confirmed slot A only.
