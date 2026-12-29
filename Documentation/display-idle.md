# Physical display inactivity

Both idle deadlines are in **seconds since the last physical key activity**, not in seconds since the previous stage. Dim reduces the requested backlight to roughly half, subject to LED steps. Off blanks the backlight only: the framebuffer, processes, Bluetooth and SSH keep running. Both deadlines default to 0 (never). When both are nonzero, dim must be earlier than off.

System stores the device-wide policy in `/etc/pios/display.conf` on the active card. Example:

```ini
dim=30
off=60
fps=0
rotation=90
mode=0
```

`dim` and `off` are required in a saved record (0–2,147,483 each). Optional `fps=0` is uncapped, `rotation=90` is landscape and `mode=0` selects the default PIO path. For actual controls/valid modes see [display](display.md). The [policy parser and writer](../drivers/video/idle.c) validate settings before saving; a failed save does not change the running timeout values.

Holding a physical key postpones dim/off. The first physical gesture after dim/off wakes the screen **without** also typing, switching apps or invoking power. Remote input/network traffic does not count. `light status` reports requested brightness (not the temporary dim level or measured luminance). Changing it remotely does not wake a blanked panel.

## Foreground keep-awake leases

A game/player can set `FBIO_KEEP_AWAKE_SET` on its own writable framebuffer (scalar 1 to enable, 0 to release); `FBIO_KEEP_AWAKE_GET` reads that descriptor's request. Only a visible physical owner or focused window counts. Close/exit, stop, loss of focus and local modal screens revoke or suspend the effect. Changing focus cannot wake an already blank display. Releasing the effective hold starts a fresh inactivity interval.

Use `display awake` to see the effective owner's PID (or no hold). [Light operations](../include/pios/light.h) also expose configured deadlines, current state and an optional temporary brightness pulse. A pulse does not alter brightness policy, prolong idle time or wake a dark panel. [Framebuffer ABI](../include/pios/display.h) · [focus/ownership regression](../tests/idle_inhibit_arm.py) (`make check-keep-awake` with ARM test dependencies).
