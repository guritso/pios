# NOR crash diagnostics

Use `dmesg --previous` as root on the first boot after an incident. Save
the output before rebooting again. Use `dmesg --all` for this boot.
The two sources in the previous-boot report are independent and may
describe different boots when the card was absent or replaced.

## Runtime watchdog

After the normal boot health handoff succeeds, the NOR kernel starts
the board watchdog in 60 second reset mode. The main loop reloads it
every five seconds after returning from scheduling and the update worker.
The interrupt handler never feeds it. A single blocked process does not
trigger a reset if the main loop continues to run. An ADI refresh failure
is logged and retried. A failed initial arm disables RAM tracking.
The existing A/B trial watchdog and confirmation policy remain separate.
A confirmed kernel stays confirmed after a runtime reset.

## Storage

* Three bounded files under /var/log/kmsg[0-2].bin store the last 32
  kernel events, release, uptime, generation and shutdown intent. The
  newest valid snapshot at startup is excluded from current writes.
  A checksum rejects incomplete data. It does not authenticate the card.
  With no usable SD, the kernel continues with RAM diagnostics.
* A snapshot is attempted after the health handoff, every 15 seconds
  when the log has changed and swap I/O is idle, and on orderly exit.
  A failed write or unmount disables writes for the rest of the boot.
  A hard stop can lose recent events. FAT metadata damage or a card
  failure can also prevent recovery.
* The 256-byte window at 0x143b0100 in the low end of the boot stack
  follows the key and timing handoff. The kernel cleans the cache line
  containing the last dispatch phase and PID. On a privileged abort or
  undefined instruction it also saves r0-r12, SP, LR, PC, CPSR, fault
  kind, FSR and FAR, then waits for the watchdog without calling FatFs.
  FSR/FAR availability depends on the trap. The dump stays in RAM and
  is accessible through the root-only previous-log syscall. A hard
  lockup without an exception can leave only the last dispatch marker.
  A power cut, boot ROM or memory initialization may destroy both.
  Retention through physical reset has not been established.

An unclean marker means no orderly exit was recorded. It cannot separate
power loss from a watchdog reset. A recorded task was the last observed
dispatch, which is insufficient on its own to assign cause.

## Verification

* `make check-crash` uses a host storage model with injected short writes,
  absent SD, foreign files and corrupted retained data.
* `make check-crash-arm` runs the NOR image under Unicorn with modeled
  ADI registers and injects an ARM926 SVC data abort. This checks reload
  transactions and saved register values. It cannot measure reset time.
* `make check-nor-builtins` executes the ARM applet with a previous log
  fixture. Keep a matching build/ELF for symbolizing a captured PC.
