# Read the previous NOR boot's diagnostics

As root on the **first boot after an incident**, run `dmesg --previous` and save the result before rebooting again. `dmesg --all` is the current boot's retained log. An **unclean** marker means only that no orderly exit was recorded. It cannot distinguish a watchdog reset from power loss, and the last scheduled PID is not necessarily the cause.

| Source | What can survive |
| --- | --- |
| microSD snapshots | Three bounded files, `/var/log/kmsg0.bin` through `kmsg2.bin`. The newest valid snapshot at startup is protected while this boot alternates the others. Each stores up to 32 log events, release, uptime, generation and shutdown intent. A checksum detects incomplete data, not malicious edits. |
| Retained RAM | A 256-byte window at `0x143b0100` can preserve the last dispatch/PID. A privileged fault can also record registers, PC, CPSR and fault address/status when available. No filesystem write is attempted from the exception path. A power loss or ROM reinitialization can erase this data; retention through a physical reset is not established. |

The SD recorder attempts a snapshot at startup after health handoff, every 15 seconds if there are new events and swap I/O is idle, and on orderly exit. Write failure or unmount disables snapshots for the rest of that boot. The two sources may describe **different boots**, for example after a card change. Keep the corresponding kernel ELF if you need to symbolize a PC.

On a healthy NOR boot the runtime watchdog is set to 60 seconds. Only the main loop feeds it, about every five seconds; an interrupt alone cannot mask a stalled main loop. A blocked individual process does not imply a reset. This is separate from [A/B trial and confirmation](vita-reset.md): a runtime reset does not unconfirm an already confirmed release.

[Host recorder fixture](../tests/crash.c): `make check-crash` checks short writes, absent media and corrupt data. [ARM fixture](../tests/crash_arm.py): `make check-crash-arm` uses the NOR build and modeled registers. Neither measures hardware reset time.
