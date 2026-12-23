# System 2.1.0

A native PiOS settings and diagnostics application for the 160x128 display.
It preserves the selected item when returning to the scrollable icon menu and
uses the desktop appearance preference or an explicit `--light`/`--dark`.
Up/down selects a row, OK opens or changes its setting, Back returns.
The Green/Dial key refreshes information or takes a new log snapshot.
No application-specific kernel rendering or hardware simulation is involved.

- About displays the actual kernel identification, human-readable uptime,
  and the System package version.
- Bluetooth has one service toggle with observed On/Off/transition/failed
  state, discovery with start/stop and live results, saved peers, per-device
  pair/connect/forget, current target and explicit reconnect/disconnect,
  and a separate diagnostic menu for status, traffic, radio, CM4 and registers.
  The kernel's tty1/local console authorization is unchanged. Discovery is
  refused while linked; disconnect explicitly first. Pair/connect/forget
  revalidate the selected MAC and ID against the current device list.
  Disruptive choices use a confirmation screen, with Cancel selected initially.
  A submitted request is never shown as a completed connection.
- Battery displays the real estimated percentage (when supported), battery
  voltage, presence/external supply and overvoltage indicators. External
  power is not presented as proof that charging is active.
- Memory presents kernel-reported usable RAM and independently enabled RAM/SD
  swap. There is no fabricated total or percentage.
- Storage uses actual mounted-volume sector counts and shows progress while a
  FAT scan is in progress; updates periodically.
- Display reads the current requested display brightness with the generic
  `LIGHT_DISPLAY_READ` API and the actual keypad illumination level.
  Older kernels without the display readback show it unavailable; no default
  percentage is assumed and no relative adjustment is made without a reading.
  Screen timeout independently configures dim (~half the requested backlight)
  and fully off, both measured from the last physical input. Never disables
  that stage. Changes are staged in the UI until Save, then persisted via the
  generic idle-policy API. The first complete physical gesture wakes the screen
  without executing any command. See Documentation/display-idle.md.
- Date/time reads the local RTC. OK enters editing, left/right selects a field,
  up/down adjusts it, OK submits the edited date, Back cancels.
  The setter is asynchronous and success is shown only after the real ticket
  completes.
- Network presents PAN status/IPv4, gateway and MTU where available.
- Services enumerates the registered services, provides explicit start,
  stop/restart confirmations and read-only service details.
- Logs browses actual kernel ring records by serial number, using a new
  snapshot on Green. It reports stale records instead of displaying a later
  reused slot as the requested event.
- Power calls the existing shutdown syscall only after deliberate confirmation.

Build with `make -C apps/system`. Run the signed ARM package regression with
`make -C apps/system check` against a compiled PiOS ARM kernel.
