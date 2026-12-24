# The local display server

PiOS can run a real userspace compositor on its physical VT. The kernel supplies
frame storage, per-client input and a scoped control handle. It does **not** know
window titles beyond process names, applications, decorations, shortcuts for
window management, or a layout. The bundled Desktop uses fullscreen windows and
a switcher; it is not a nested desktop, GPU driver, Wayland server, or overlapping
window manager.

## Who owns the screen?

1. A local program acquires `/dev/fb0` (write) and `/dev/input0` (read).
   Opening `/dev/wm0` (read/write) then claims the session. Owning just one
   device, running a remote shell, or exporting `DISPLAY` is not sufficient.
2. The server starts graphical clients with `spawnve_flags(..., SPAWN_NEW_PGROUP)`.
   Descendants opening ordinary `fb0`/`input0` get virtual endpoints, including
   older packages that never mention the new protocol. Clients sharing the
   server's group are rejected rather than making a close signal hit the server.
3. Only the server reads the physical keypad and submits pixels to the physical
   LCD. It chooses whether a key is an action (e.g. switch windows) or is
   delivered to the focused client. SOS+OK always escapes to the physical shell.
4. With no server, existing games and the standalone graphical Terminal still
   acquire the physical devices directly. No service or extra surface exists
   in that mode.

The server and device endpoints are exclusive and not inherited or duplicable.
The trusted server controls its own session, not another VT, SSH client or unrelated
process. This is not a desktop privacy sandbox: existing authorized screenshot
and overlay APIs still act on the **physical** scene.

## Protocol

`include/pios/wm.h` is the wire ABI. All paths, process identities, dimensions
and return values are checked; there are no kernel mappings of foreign
userspace addresses into a client.

| Request | Meaning |
| --- | --- |
| `WMIO_WAIT` | Sleep until coalesced lifecycle, damage or actual physical-key readiness. Integer milliseconds; 0 polls, UINT32_MAX waits indefinitely. Returns event bits, or zero on timeout. Synthetic 40 ms input ticks alone don't wake this wait. |
| `WMIO_NEXT` | Enumerate video clients in increasing PID from `after`; zero at end. Returns title, group, revision, cumulative dirty rectangle. The enumeration is streamed rather than a fixed-size snapshot. |
| `WMIO_FOCUS` | Select one client PID; 0 routes no keys (server UI). Changing focus discards queued keys for the former focus and tells it to clear held keys via `INPUT_DROPPED`. |
| `WMIO_KEY` | Deliver a key press/release/drop only to the focus's input queue. Virtual clients get their own coalesced ticks. Existing routing and PTY-wait requests work on the virtual input. |
| `WMIO_COPY` | Copy a checked RGB565 rectangle into the server's chosen writable destination (stride in pixels). Source is the requesting session's retained client surface. |
| `WMIO_SIGNAL` | Request INT, TERM, HUP or KILL of the target window's own process group. Unrelated PIDs and the compositor's group cannot be targeted through this handle. Signal handling and job cleanup remain normal process semantics. |

A 160×128 RGB565 surface consumes ten 4 KiB pages (40 KiB), zeroed on
allocation and freed on close, plus a small window record. Input-only opens
do not allocate video pages. There is no configured window count; memory
exhaustion rolls back a partially allocated surface. Applications' own render
buffers and code consume additional RAM, so the number that fits varies.

Writes retain the latest frame. Changed rows accumulate in one damage box; a
client that paints many times before the box is consumed does not create a
per-frame queue. A read of a smaller rectangle does **not** clear larger dirty
state: the server is notified again. A copy covering the accumulated damage
acknowledges it. Unchanged frames cause no damage event. The compositor waits for a writable
physical submission slot before copying and acknowledging client damage.
A focused client's immediate-presentation request is honored; the physical
output owner normally uses event-driven scheduling. A global output cap can
be set without waking/rendering unchanged surfaces. Keys interrupt waits.
An app that opts into
`FBIO_WAIT_WRITABLE` sleeps for its pending frame to be consumed, subject to its
timeout; this is not a display-refresh measurement. Closing either physical
device or the server handle invalidates old client endpoints, releases surfaces
and hangs up the attached groups. Reopening a server cannot revive stale FDs.

The first Desktop is deliberately fullscreen-only: use SOS+6 for the running
apps list and red to close the focused group. Its client and launcher visuals,
themes, page size and keybindings are all userspace policy. It does not yet
offer tiling, overlapping decorations, arbitrary client sizes, or GPU acceleration.
The protocol supports composing several retained rectangles into a single output.

An input owner may opt in to `INPUT_ROUTE_FN` via `INPUTIO_ROUTING` to
receive otherwise unreserved Fn chords (`INPUT_FN | key`). System recovery,
power, brightness, local captures and existing reserved chords stay global.
The compositor decides its own window-switching binding from its configuration;
normal keys remain available to the focused client. Forwarded key events retain
their original timestamps, so delayed composition doesn't turn taps into holds.

The system defaults to its normal local-shell boot target. Installing a
compositor does not start it automatically. To select a graphical session on
boot, configure `/etc/pios/session.conf` as described in [Local graphical
login](local-session.md). This applies only to the primary native login, not
SSH or graphical PTYs; the ordinary local shell remains available via SOS+OK.

## Verification

`make check-wm` runs a real ARM userspace server and nine independently spawned
clients against a disposable microSD. It checks pixels across noncontiguous
page boundaries, focus isolation, cumulative damage, waits without tick wakeups,
group shutdown, session revocation and exact page-count restoration.
`make -C ../pios-repository/apps/desktop check` exercises installed Breakout, Sky and Terminal in
the actual graphical compositor. `make check-ptmx` and `make -C ../pios-repository/apps/terminal
check` cover the owner-scoped PTY and standalone app.
`make check-screenshot-shortcut` compares actual offline PNG pixels from the
TTY, a direct game and a server-composed client, plus the physical SOS escape.
Physical-device performance and LCD refresh rate are separate measurements.
The HUD counts distinct completed physical scenes, not submitted drawing
calls or the panel's refresh rate; its CPU field refers to the physical
output owner (the compositor in a graphical session).
