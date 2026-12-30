# VITA IV NOR boot and kernel updates

An installed VITA IV can boot PiOS on battery without a USB host or microSD. The reset loader, kernel slots and board configuration **are not** interchangeable binaries. The public source includes no ready-to-flash factory image, production keys or handset dumps. A/B protects a kernel update, not a bad initial installation, damaged loader or lost factory data. Use [USB RAM development](vita-iv.md) for work that does not require an installed system.

The following instructions apply to the installed layout 1. The separate
[experimental layout 2](nor-v2.md) assigns 1,792 KiB to each kernel slot.
Its offline images require a different loader and cannot be installed by
updating an existing slot.

## Power key and first frame (both layouts)

The ARM can start before the one-second power-key qualification finishes.
Immediately after ADI setup, the loader checks POR_SRC_FLAG (SC6531E
§13.1.1.94, 0x82001574). If PBINT is debounced and the key has not yet
latched, it requests POR_SW_FORCE_ON before starting the display. An ADI
timeout leaves the original hardware timing in effect. This path does
not change the long-press reset threshold.

The loader writes each native row in its own window with display output
disabled, then issues DISPON and restores the full window for recovery.
The ARM tests check register writes, GRAM data and command order. Only
a battery-powered cold boot can validate key release and visible artifacts.
Updating a kernel slot alone leaves the installed loader unchanged.

In one battery-only cold boot on a layout 2 VITA IV with loader
`46173a3`, the tester released Power as soon as the logo appeared.
The handset stayed on and the right edge of the logo was clean.
The loader reported 262 ms for the splash. PiOS 1.0.2 confirmed boot
from slot A and accepted an SSH connection over Bluetooth PAN.

## Reset path and storage map

1. The [reset stub](../boot/vita/reset.s) enters internal RAM. [Cold setup](../boot/vita/cold.c) configures the board's remap, clocks and static-memory controller, checks that the two halves of pSRAM are distinct, then moves the boot stage to `0x14280000`.
2. The [stage](../boot/vita/stage.c) attempts an early logo on the known 128×160 panel. A failed panel check does **not** authorize a kernel or prevent normal verification. A matching recent handoff lets the kernel keep the frame rather than black it out and reset the controller.
3. The [A/B selector](boot-ab.md) authenticates the release manifest and copied RAM bytes before handoff at `0x14000000`. Current NOR releases store a self-extracting [LZ4 `zImage`](../tools/pack_nor.py); the [extractor](../boot/vita/packed/entry.s) relocates to `0x14180000` before expanding back to the kernel base. The maximum expanded image is 1.5 MiB. USB RAM builds have a different format.
4. For a new trial, the loader first verifies a confirmed fallback, records the attempt and arms the nominal 60-second board watchdog. The kernel confirms only after at least three seconds, a live userspace service-supervisor request loop and no pending shutdown; a network lease is not required. If reset happens before confirmation, the next boot skips the tried image. [Kernel check](../init/main.c) · [confirmation](../boot/vita/health.c).

| NOR offset (end exclusive) | Purpose |
| --- | --- |
| `0x000000–0x100000` | Stock prefix; the composer changes the reset destination word at `0x24`. |
| `0x100000–0x200000`, `0x200000–0x300000` | Signed slots A and B (1 MiB each): header + stored payload + three state pages. |
| `0x300000–0x381000` | Retained stock resources, directory and padding; not a third slot. |
| `0x381000–0x3a8000` | Loader reservation; the linker rejects an overflow into NV. |
| `0x3a8000–0x400000` | Factory/running NV; not kernel-update space. |

The two slots replace original stock resources: restoring only the reset vector does **not** restore stock firmware. [Composer checks](../tools/vita_nor.py) require two identical original dumps and a specific known baseline; another SC6531E handset is not automatically compatible. Even if space looks erased, it is not evidence it is available. If neither slot authenticates, the loader reports failure on a supported panel and halts. It does not start a USB writer or silently repair the phone.

## First NOR boot: local shell versus networking

No card is needed for the local rescue shell. Networking additionally needs the board controller packet, the [PAN credentials](pan.md) and a private 32-byte rolling seed on a healthy writable microSD. The [NOR startup code](../init/main.c) advances and reads back the seed **before** starting the radio. A missing, zero, invalid or unwritable seed logs `pan boot.rng unavailable` and leaves local boot working. `tools/pan_card.py` provisions the SSH identity and password verifier, **not** this seed.

For the first setup only, after provisioning the correct card, use the [layout resolver](../tools/syscfg_schema.py) rather than guessing its path. From the checkout, set `CARD` to that FAT card's actual mount point (not a block device). The example creates a new file exclusively and never prints its bytes:

```sh
PYTHONPATH=tools python3 - "$CARD" <<'PYSEED'
import os, secrets, sys
from pathlib import Path
from syscfg_schema import provision_paths
card = Path(sys.argv[1]).resolve()
if card == Path("/") or not card.is_mount() or not (card / "etc").is_dir():
    raise SystemExit("expected the mounted and provisioned PiOS card")
seed = provision_paths(card)["seed"]
os.umask(0o077)
seed.parent.mkdir(parents=True, exist_ok=True)
with seed.open("xb") as out:
    out.write(secrets.token_bytes(32))
    out.flush()
    os.fsync(out.fileno())
PYSEED
```

If it already exists, do not overwrite it during normal setup. Unmount the card cleanly. Cloning or restoring the card can repeat seed state: provision fresh independent randomness before using a restored clone for networking. Do not treat a removable FAT card as encrypted storage.

## Online updates on a confirmed NOR boot

**One reboot** is sufficient when a compatible installed kernel can stage its successor while running. Use the resident package manager, or a compatible standalone version, with a signed catalog containing `kernel` and a healthy, writable SD-backed temporary volume.

```sh
pkg -Syu
bootctl status
```

Wait for **pending reboot** and check the target version. Then run `reboot`; after startup use `bootctl list` and `bootctl status` to check the running star and confirmation. Do not reboot in the middle of checking, erasing, writing or verifying. If you only want the kernel from an already synchronized catalog, use `pkg -S kernel`. Older kernels without `SYS_BOOTCTL` require the SD bootstrap below. For transitions from integer releases to component versions, see [the package contract](pkg.md) and [version encoding](../include/pios/release.h); releases through 12.0.0 use the old integer IDs.

The [live updater](../boot/vita/live.c) retains the downloaded staging file independently of the terminal, verifies the running slot and signed candidate plus catalog digest/version, then erases/programs the **inactive** slot. It verifies NOR readback and commits last. The running kernel stays in RAM. Operations yield between sectors/pages; do not assume network or keypad latency will remain unchanged. Reconnect and use `bootctl status` if the terminal disappears. `bootctl list` reports markers, **not** a fresh cryptographic verification of every slot.

The [current power gate](../drivers/power/battery_internal.h) requires a present battery, complete ADC sample, clear overvoltage flags and clear CV-low. On battery alone, supply-ready must be clear and the estimate above 10%; on external power, supply-ready must be set and estimated terminal voltage within 3600–4200 mV. Check `battery status` rather than judging by cable presence. Earlier releases may be stricter; the running kernel decides. A rejected check is not permission to force an update.

**Kernel rollback does not roll back apps or data.** `pkg -Syu` handles app upgrades first and skips the kernel if an app upgrade fails. Already-upgraded apps remain installed after a failed kernel trial; publish packages that are compatible with the fallback. `bootctl rollback` is **not a preview**: it consumes a pending trial, or, if both banks are confirmed, authenticates the other one and retires the running bank's last sector (including its commit marker). The latter leaves only the previous kernel bootable until a new update. Reboot is needed to switch. Automatic trial fallback and manually retiring a good bank are different operations.

## Updating an installed system via SD bootstrap

For older systems the [early updater](../boot/vita/sd_update.c) reads a signed bundle from the card **during startup**. On 12.1+ the preferred inbox is `/boot/update.ab`; `/sd/update.ab` is the legacy location and the only one recognized by 12.0 and earlier. Publish a completed, verified file by renaming a temporary file on the same card. Do not place copies in both inboxes. SFTP intentionally does not export `/boot` directly. Use the [documented card and transfer layout](filesystem.md).

On a confirmed NOR boot, before radio/userspace start, PiOS [claims the request](../boot/vita/sd_claim.h) as `update.run`. It refuses conflicting requests or an existing claim rather than overwriting either. After verification and inactive-slot readback it marks the trial pending; **the following boot** tries the new version. A failed trial or interrupted installation does not automatically reinstall the claimed file. Inspect the log and explicitly archive/remove that claim before staging a later request. USB RAM boots ignore these inboxes. Do not mix the manual inbox with an online package update.

## Build and verification

- `make check-boot-ab` checks host/ARM selection and the host live-update worker without a handset. `make check-vita-recovery-readonly` separately tests the [USB read-only agent](vita-recovery-readonly.md) with synthetic NOR.
- `make vita-kernel` requires compatible **owner-supplied** board fixtures (`backup/leitura1.bin` and `backup/leitura2.bin`, not public), a matching `FPHELPER`, the pinned networking dependencies and liblz4. The build writes `build-vita/pios.bin` (raw RAM layout), `build-vita/zImage` (stored NOR payload) and `build-vita/nor-size.json` (raw/stored component sizes and remaining slot budget). Sign the packed payload with an increasing release; the maximum **stored** kernel is 1,046,928 bytes. The [size check](../tools/check_ram.py) accounts for header and markers.
- `make vita-loader AB_PUBLIC="$PUBLIC_KEY"` embeds the **public** NOR verification key; the private signing seed belongs only on the signing host. `make check-vita-reset` additionally exercises the reset path and packed payload in an **emulated** controller with a test key and those board fixtures; it does not deploy an image.
- A first NOR installation or factory restore is a distinct, device-specific operation. Do not attempt it from the public checkout alone. Keep two independently verified original backups and compatible recovery tooling outside the device and Git. Do not post a flash dump or signing/SSH credentials. A transport progress bar is not verified readback. The factory FDL2 returned `0xA4` at completion on a run where two subsequent independent full reads matched the intended image. If completion is ambiguous, stop: verify private readbacks rather than resending a write as a diagnostic.

## Measured behavior

On the original VITA IV, independent battery-only boot (including without a card) and a normal B-slot trial/confirmation were observed. A deliberately unconfirmed SD-staged test returned to the previous system and PAN SSH reconnected. This is physical evidence of the boot/automatic fallback path; it is not an endurance or power-cut qualification, nor an on-device test of the newer **manual** live rollback command.

For an earlier, uncompressed 1,031,976-byte confirmed kernel, an FDL1 RAM probe measured a 259–260 ms early splash and 5.904 s of metadata/signature/copy/hash work on the normal single-image path. On the first cold A6 **trial**, the loader measured 12.068 s from stage entry to handoff while checking two images; the kernel logged the first desktop framebuffer open 4.017 s after kernel entry. These are different clocks, not current packed-kernel performance or power-button-to-visible-desktop times. To measure wall time, run `python3 tools/boot_time.py` and mark power press, first visible logo and first visible desktop (or pass `--laps LOGO DESKTOP`); optionally correlate with a log from the same run.
