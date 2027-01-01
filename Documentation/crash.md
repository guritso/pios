# Read the previous NOR boot's diagnostics

As root on the **first boot after an incident**, run `dmesg --previous` and save the result before rebooting again. `dmesg` shows the last 64 lines, kept in RAM. `dmesg --all` also prints the [log file](#kernel-log-file), including earlier boots. An **unclean** marker means only that no orderly exit was recorded. It cannot distinguish a watchdog reset from power loss, and the last scheduled PID is not necessarily the cause.

| Source | What can survive |
| --- | --- |
| microSD snapshots | Three bounded files, `/var/log/kmsg0.bin` through `kmsg2.bin`. The newest valid snapshot at startup is protected while this boot alternates the others. Each stores up to 32 log events, release, uptime, generation and shutdown intent. A checksum detects incomplete data, not malicious edits. |
| Retained RAM | A 256-byte window at `0x143b0100` can preserve the last dispatch/PID. A privileged fault can also record registers, PC, CPSR and fault address/status when available. No filesystem write is attempted from the exception path. A power loss or ROM reinitialization can erase this data; retention through a physical reset is not established. |

The SD recorder attempts a snapshot at startup after health handoff, every 15 seconds if there are new events and swap I/O is idle, and on orderly exit. Write failure or unmount disables snapshots for the rest of that boot. The two sources may describe **different boots**, for example after a card change. Keep the corresponding kernel ELF if you need to symbolize a PC.

## Kernel log file

NOR kernels append every kernel log line to `/var/log/kernel.log`. Lines go to the 64-line RAM buffer first, so logging works before the card is ready. They are written about every five seconds when there is something new, sooner once 32 lines are waiting, and at shutdown or unmount. A sudden power cut can lose the lines not yet written.

- Each boot starts with `--- boot, kernel X.Y.Z ---`. Times restart at each boot.
- After 256 KiB the file becomes `kernel.log.1`, replacing the older one.
- While a program has the file open for reading, new lines wait in RAM. If more than 64 accumulate, the file records `--- N lines lost ---`.
- A write error or unmount stops the file until the next boot. `dmesg` keeps working from RAM.

`make check-kmsg` tests this on a FAT image; `make check-kmsg-arm` tests `dmesg --all` on the NOR build.

On a healthy NOR boot the runtime watchdog is set to 60 seconds. Only the main loop feeds it, about every five seconds; an interrupt alone cannot mask a stalled main loop. A blocked individual process does not imply a reset. This is separate from [A/B trial and confirmation](vita-reset.md): a runtime reset does not unconfirm an already confirmed release.

[Host recorder fixture](../tests/crash.c): `make check-crash` checks short writes, absent media and corrupt data. [ARM fixture](../tests/crash_arm.py): `make check-crash-arm` uses the NOR build and modeled registers. Neither measures hardware reset time.
