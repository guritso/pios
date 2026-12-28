# VITA IV USB recovery reader (blue screen)

This optional SC6531E RAM-only agent is independent of the normal PiOS
bootloader, kernel, and the factory UniFlash FDL2 tool. It displays a blue
160×128 landscape recovery screen with real progress while reading the
mapped 4 MiB NOR. It cannot erase/program NOR, access SD, run a user-supplied
address/length command, jump into a kernel, or reset the handset. It never
appears on normal battery startup. The proprietary FDL2 writer is unchanged;
this UI cannot report progress inside proprietary FDL2 when that binary
owns the processor.

## Build and offline test

From the PiOS checkout with Clang/lld, LLVM tools and the existing SDK:

```sh
make vita-recovery-readonly
make check-vita-recovery-readonly
```

The build prints the SHA256 of `build-recovery/recovery.bin`. The ARM
regression uses synthetic data, not a live device or signing key; it also
renders PNG previews from the exact ARM LCD framebuffer into
`build-recovery/`. It tests 8 MiB in two independent passes, exact pixel
rotation, progress after ACK, malformed ACK failure and no writes outside
RAM in the protocol model. The host regression tests wrong offset, CRC
corruption and differing passes as well as exact verified transfer.

## Make a private backup

Use the existing Arch monitor tools `spd_dump` and `nor_fdl1.bin` from
`~/VITA-IV/projetos/02-monitor-pc/bin`. Keep the microSD out, disconnect
the powered-off VITA, avoid other Spreadtrum devices and competing USB
watchers. The agent uses the same exclusive lock as the existing monitor.
Specify the physical USB sysfs port (on the validated Arch workstation,
`3-1`), the approved binary SHA256 from the build, and a fresh directory
outside the repository. Do not start a reader on an unintended handset.

```sh
uv run --offline --no-project --with pyusb --with unicorn --with pynacl \
  python -B tools/vita_recovery_read.py \
  --image build-recovery/recovery.bin \
  --sha256 <approved-agent-SHA256> --port 3-1 \
  --read-nor "$HOME/vita-backup-example"
```

When READY appears, hold key 1 and connect USB. Wait for
`VERIFIED two identical readbacks; safe to disconnect`. The agent
independently reads the mapped NOR twice in fixed 4,096-byte blocks
and waits for the host's exact phase/offset ACK after every block.
CRC32 detects transport corruption; the host writes private files
`read1.bin` and `read2.bin`, fsyncs and rehashes them, then compares
full byte equality before telling the VITA to display VERIFIED.
Every ACK advances actual progress; the final state is not inferred
from a transfer bar alone. The reader uses no FDL2. On a timeout,
invalid ACK, CRC failure or differing files, disconnect only when the
host indicates it has stopped; a partial file is not a verified backup.
The host does not retry automatically or request reset.

The dumps may contain device-specific and private data. Keep the
directory private (0700), files 0600, and outside Git. For a durable
backup, store the verified pair and SHA256SUMS on the host. This
reader does not replace the recovery/install safeguards in
[vita-reset.md](vita-reset.md). It validates mapped readback; it is not
a firmware writer, arbitrary memory debugger or raw BootROM copier.

## Physical validation, 2026-12-27

The 9,488-byte agent (SHA256
b4a9ed9e470239159f09365a394d5189f09e46cce548b372b80917a389e32273)
ran on the VITA IV with LCD rc=0. The owner saw the blue status UI
while the host ACKed 2,048 blocks and verified two 4,194,304-byte reads.
Both complete files matched byte-for-byte and SHA256
a59a0061fb323896d52e4de3bfcdd2b11f2a4778de43dd3c91d1223a34578758.
Compared to the previously verified installation image, exactly 1,024
bytes changed: A6's two marker pages transitioned from FF to 00 after
the physically confirmed boot. Both signed payloads, loader and all
factory/NV bytes were otherwise identical. No NOR/SD mutation, FDL2
or reset/jump occurred. The verified copies were saved privately
outside the repository. The build reproduces precisely the physically
tested agent; the default SDK USB code is unaltered by the optional
recovery compile flag.

The Linux reader copies the approved image to a sealed memfd before
waiting for USB. The uploader inherits that descriptor and reads via
/proc/self/fd. A rebuild during the wait cannot replace the selected
payload. If the host cannot seal the file, the reader stops before upload.
