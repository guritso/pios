# USB-only NOR reader (blue recovery screen)

This is a separate, temporary **RAM** program for the SC6531E VITA IV. It reads the fixed 4 MiB mapped NOR twice and displays progress on the panel. It cannot flash or erase NOR, write the microSD, select an arbitrary address, start a kernel or request reset. It does not appear on a normal battery boot and cannot display progress for a proprietary flash writer that owns the CPU.

## Reproduce without a device

```sh
make vita-recovery-readonly
make check-vita-recovery-readonly
```

The first target uses Clang/LLD, LLVM tools and the bundled SDK; it prints the SHA-256 of `build-recovery/recovery.bin`. Keep its matching ELF if you will use the reader. The [host protocol fixture](../tests/vita_recovery_host.py) uses synthetic bytes. The [ARM test](../tests/vita_recovery_arm.py) emulates the agent, renders progress previews and checks the exact 40,960-byte rotated LCD stream. Both are offline: **these targets never attach to USB**.

## Making a private backup with the board-specific transport

Use the [USB console](pios-usb.md). Set `PIOS_USB_BIN` to the directory containing
the expected SC6531E FDL1 and spd_dump. Stop competing monitors, disconnect
the phone and keep the card out. Use the reviewed recovery binary's SHA256,
a physical port and a new private output directory outside this checkout.

```sh
tools/pios-usb backup --agent-sha256 "$AGENT_SHA256" --port "$PORT" --out "$OUT"
```

At the reconnect prompt, hold 1 on the powered-off phone and connect USB. The frontend verifies that the binary matches the ELF and expected digest, seals those bytes before waiting, and requires a fresh connection on the specified port. The agent sends 4,096-byte blocks; the host checks CRC32, pass and offset before acknowledging. After 2,048 blocks it fsyncs and rehashes `read1.bin`/`read2.bin` and compares the complete files byte for byte. Wait for **VERIFIED two identical readbacks; safe to disconnect**. A failed or interrupted run is not a verified backup; the reader does not automatically retry.

Keep those dumps private (directory 0700, files 0600). They contain device-specific data and are not sample files to attach to an issue. Store verified copies and checksums away from the phone. This is a readback, not a restore tool or proof that a handset can be recovered from any failure.

On one physical VITA IV the operator saw the blue UI, LCD setup reported success, and the host verified two equal 4,194,304-byte files. No FDL2, NOR/SD write or reset was required. [Agent source](../boot/vita/recovery/recovery.c) · [normal boot and rollback](vita-reset.md).
