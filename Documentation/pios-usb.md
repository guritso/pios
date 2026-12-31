# PiOS USB console

Run `tools/pios-usb` for the menu, or put a symlink on PATH. Run
`pios-usb status` to see the device, queue and systemd monitor. The port
is the part before the first colon in a device ID, e.g. `3-1`. Use the same
physical port throughout. Disconnect before starting and connect the powered-off
handset holding its USB boot key when prompted. **VITA IV uses 1.** Other
models may use a different key even with the same chip. Check the board
profile before using a loader intended for this phone. Stop any other USB monitor first.

| Command | Operation |
| --- | --- |
| `boot [pios.bin]` | One RAM boot with controller provisioning |
| `image` | Prepare build/pios-usb.bin using the local repository settings |
| `queue [pios.bin]` | Atomically queue a direct RAM boot, without starting the monitor |
| `watch` | Run the queue monitor in the foreground until Ctrl+C |
| `probe` | Run the RAM board diagnostic in read mode |
| `backup` | Save two independent NOR reads under a new private directory |
| `verify expected.bin` | Require both reads to match the supplied image |
| `kernel update.pab` | Back up, then install a newer signed trial on layout 2 |
| `loader loader.bin` | Replace only the loader region in a full write |
| `install image.bin` | Install a complete layout 2 image preserving live NV and tail |
| `restore backup.bin` | Restore the original stock dump or confirmed layout 2 image including tail |

Run `pios-usb image` before `boot` or `queue` without an explicit filename.
Both default to `build/pios-usb.bin`. The image and probe commands default to
layout 2, where the factory pin and keypad tables have been replaced. They
build a separate RAM binary with a board profile derived from your verified
factory dumps. For a phone still running factory firmware use `image --stock`
and `probe --stock`. The ordinary probe finishes at `PROBE read complete`.
Disconnect USB then to power down. An all-FF SFDP response means the parameter
table was unavailable, even if the other reads succeeded.

Use `boot --ab SLOTS PUBLIC_KEY` or `watch --ab SLOTS PUBLIC_KEY` for host-side
A/B tests. The legacy Bluetooth bridge requires `--bridge` instead of host A/B.
Only `probe --watchdog` requests the 60-second reset diagnostic.

Use `--out DIR` for a new backup directory outside the checkout. Writes require
`--port PORT` (or a prompt) and typed confirmation. First run a preflight with
`pios-usb kernel update.pab --check before.bin`. All four write commands support
this offline mode. It checks image structure, signatures where applicable and
compatibility with the supplied snapshot. Use a trusted bootloader build and
verify the printed SHA256 independently. Loader code itself is unsigned.

The blue screen is used by the RAM recovery agents. The backup agent contains
no NOR writer. The installer commits a trial only after signature and flash
readback checks. It requires a confirmed fallback and a second confirmed or
empty bank. Boot on battery to try the update. The desktop monitor does not
confirm a trial.

**Full writes** use the external FDL2, which can change protection registers,
and rewrite 4 MiB even for a loader change. Use a charged battery and stable
cable. The display stays black throughout FDL2. Check progress on the host.
At the verification prompt unplug USB, remove the battery, reinstall it
with USB disconnected, then reconnect to the same port holding the boot key.
The RAM reader now shows a blue screen. The console saves two matching backups and
`expected.bin` before starting. A final 0xA4 is inconclusive. Follow the
reconnect prompt for a fresh read-only comparison. After an uncertain transfer,
do not repeat the write. Use `verify` with the saved expected image once the
transfer has ended. Keep all dumps private.

## Local dependencies

Linux, uv, make, Clang/LLD, LLVM utilities, libusb and device permissions.
The launcher resolves PyUSB, PyNaCl and Unicorn. Configure these paths as needed.

- `PIOS_USB_BIN` for spd_dump, nor_fdl1.bin and servidor
- `VITA_BACKUP` for matching original leitura1.bin, leitura2.bin and SHA256SUMS
- `~/.local/libexec/pi-os/fphelper` for RAM boot provisioning
- `PIOS_AB_PUBLIC` for the raw production public key (default ~/.local/state/pios/nor/pub)
- `PIOS_UNIFLASH` for the pinned external loader.py, unicmd.py and fdls
- `PIOS_USB_PORT` for a fixed physical port

Run `make check-pios-usb` for offline host and ARM tests. The optional
`tools/pios-usb.service` uses the same console with an offline uv cache.
Run the console once before using the service. Queue an image first.

For a handset already waiting in BootROM, only backup and verification support
reusing the exact current device ID via `--connected BUS-PORT:BUS:DEVICE`.
Check `status` first. If the BootROM handshake has expired, start a fresh
session without this option. The reader waits for a stable USB identity
before starting FDL1.

After **Safe to disconnect**, unplug the cable. The RAM recovery agent requests
power-off after three consecutive 10 ms samples without external power. It
does not treat USB suspend or a host timeout as removal. The unplug check
starts only after the operation ends. Verified on a physical VITA IV using
`verify` with two matching 4 MiB reads and the previous backup.

A full `install` may include one newer signed pending bank alongside a
confirmed fallback. After the readback, start on battery and check
`bootctl status` to confirm the trial. For full writes use
`--base-sha256 DIGEST` to require that both live reads match a particular
prior state before any erase. This digest describes the current NOR, not
the proposed image.

Physical validation on VITA IV covered restore of an earlier PiOS snapshot,
loader replacement and installation of a pending 1.0.5 B with 1.0.4 A as
fallback. Each of the three FDL2 transfers returned 0xA4 at the end.
Independent pairs of 4 MiB readbacks matched their respective target images.
Stock restoration was not part of that run.
