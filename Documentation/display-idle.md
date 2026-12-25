# Physical display inactivity policy

The backlight can dim to approximately half its requested brightness and
then switch off after independently configured elapsed physical inactivity.
Both times are measured from the last physical input or the end of an
active foreground keep-awake request (not from each other).
Zero means **Never**. Both default to zero to preserve previous behaviour.
When both stages are enabled, dim must occur strictly before off.

The persistent configuration is the device-wide microSD file
`/etc/pios/display.conf` (also found under `/sd/etc/pios/display.conf`):

```ini
dim=30
off=60
fps=0
rotation=90
mode=0
```

The original dim/off-only records remain valid. Optional `fps` (0 =
unlimited, 1–1000), `rotation` (0 or 180 portrait; 90 or 270 landscape), and `mode` (0 =
default PIO, 1–5 = supported driver mode) share this file; default values
may be omitted. Set these through `display fps`, `display rotation`, or
`display mode`, or through System. The driver verifies support, saves the
complete policy and then changes live output after any LCDC scanout has retired, without resetting inactivity. The native output switches between 128×160 and 160×128; per-descriptor surface geometry remains independent. See [display ABI](display.md).

The dim/off values are seconds; valid range is zero through 2,147,483 (the
signed-wrap-safe millisecond interval). The system reads the record at
physical-console startup. Missing or invalid records use the default
disabled policy. A saved setting is staged, closed, read back and renamed
on the healthy SD; the previous file is kept until replacement completes.
A failed save does not change the running timeout policy.

## Native ABI

Use `SYS_LIGHT` with the operations in `include/pios/light.h`:

- `LIGHT_IDLE_DIM_READ`, `LIGHT_IDLE_OFF_READ`: actual configured seconds.
- `LIGHT_IDLE_SET`: r1 is dim seconds, r2 is off seconds; persists to SD,
  updates both values atomically and starts a new idle interval on success.
  Invalid ordering/range returns EINVAL; write or storage errors are returned
  without changing the runtime policy.
- `LIGHT_IDLE_STATE_READ`: awake (0), dim (1), or backlight off (2).
- `LIGHT_IDLE_INHIBITOR_READ`: PID of the currently effective foreground
  keep-awake lease, or zero if none. Arguments must be zero.
  `display awake` exposes this status without mutating it.
- The existing `LIGHT_DISPLAY_READ` always reports the requested brightness,
  never the temporary dimmed or off output. A brightness request updates that
  requested level, and does not wake a blanked panel.
- `LIGHT_DISPLAY_PULSE`: r1 is a percentage of the requested brightness
  (0–100); r2 is a positive, signed-wrap-safe duration in milliseconds.
  Temporarily scales the awake backlight, then restores the current requested
  level even if the requesting process has exited. It never changes the
  requested brightness, idle configuration, input focus, or frame pixels.
  A dimmed or blank screen stays unchanged, and an idle transition cancels
  the pulse. The latest pulse replaces an earlier one.

The SC6531E SDK's backlight control is quantised; the dimmed level is rounded
to half the requested percentage while retaining a nonzero hardware level
when the original was nonzero. Off calls the same backlight driver with zero.
The LCD controller, framebuffer, compositor, apps, network and SSH remain
running normally. There is no new suspend mechanism. Virtual input and network
activity do not reset the physical inactivity timer.

While a physical key is held, inactivity is reset. When dimmed or off, the
first physical press restores requested brightness; its entire gesture
(press, releases, chord, or held red key) is consumed, so that a wake press
cannot launch an app, insert a character, switch workspace, or initiate power
off. Subsequent separate presses work normally.

## Foreground keep-awake leases

A graphical application may request temporary display inactivity inhibition
on its existing writable framebuffer descriptor with
`FBIO_KEEP_AWAKE_SET` (scalar 1 to enable, 0 to release).
`FBIO_KEEP_AWAKE_GET` (argument 0) returns its individual request. The
SDK helper `display_keep_awake(fd, enabled)` wraps the same ioctl.
The default is off, including when opening a fresh framebuffer descriptor.
Existing kernels reject the new ioctl; applications can gracefully continue
without inhibition.

Only the currently visible physical owner or focused window can inhibit.
A compositor's own request does not override its focused client's policy.
Hidden or stopped windows, revoked/closed descriptors, process exit,
and local power/keypad-lock modal screens cannot maintain a hold.
A focused request suppresses dim and off deadlines and restores a dim
backlight; it intentionally does not wake an already blanked panel.
The normal timeout restarts when the effective lease ends. No configuration
file or requested brightness is modified. Games may default to a foreground
hold and expose a command-line option to allow normal sleep; this is
application policy, not special-cased in the kernel.

Run `make check-keep-awake` to verify real ARM owner/focus/death,
timeout transitions, no unsolicited wake, and unchanged persistent policy.
