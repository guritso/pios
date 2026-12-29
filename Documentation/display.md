# Drawing from an ARM app

The Linux [framebuffer device](https://docs.kernel.org/fb/framebuffer.html)
inspired the device path and descriptor operations. PiOS uses RGB565 and a separate PiOS event ABI. The physical panel size is fixed, but the logical output and each application surface can use landscape or portrait dimensions. See [display.h](../include/pios/display.h)
and the complete [sky app](../usr/app_sky.c).

Run `make app-catalog` on the host to build and replace the local demo catalog.
Start `make emulator`, then run `pkg -S sky` and `sky` in PiOS. Focus the
phone pane for Up and Down. OK or Enter exits. Other shells can still run commands.

## Selecting the display

The local shell starts with `DISPLAY=:0`. Remote shells start with DISPLAY
unset. Inspect the current value with `echo $DISPLAY`. For one remote
invocation use `DISPLAY=:0 sky`. For the current shell and its children use
`export DISPLAY=:0`, then `sky`. Clear it with `unset DISPLAY` or `DISPLAY=`.
The [graphics helper](../usr/graphics.h) checks the process environment
before opening the device. Both sky and breakout use it. There is one
physical display with an optional local compositor session; no network display forwarding.

The kernel permits the local shell and authenticated remote sessions
and their descendants to open these devices. A detached process gets
EACCES. Direct access does not require an environment variable.

Ctrl+C sends SIGINT to the foreground group. A short press of the red key
interrupts a graphics job. Fn+OK suspends it and opens tty1; use `fg` in
the owning shell to resume. See [sessions](sessions.md).

## Frame submission

```c
#include "user.h"
#include "graphics.h"
#include "pios/input.h"

static uint16_t surface[FB_BYTES / 2];

__attribute__((noreturn)) void _start(int argc, char **argv, char **envp)
{
    (void)argc; (void)argv;
    env_init(envp);
    int fb = display_open("line");
    if (fb < 0) sys_exit(1);
    int keys = sys_open("/dev/input0", O_RDONLY);
    if (keys < 0) sys_exit(1);
    unsigned g = display_surface_geometry(fb);
    unsigned width = DISPLAY_GEOMETRY_WIDTH(g);
    unsigned height = DISPLAY_GEOMETRY_HEIGHT(g);
    for (unsigned x = 0; x < width; ++x)
        surface[(height / 2) * width + x] = 0x07e0;
    if (sys_write(fb, surface, sizeof surface) != FB_BYTES) sys_exit(1);
    struct input_event e;
    while (sys_read(keys, &e, sizeof e) == sizeof e)
        if (e.type == INPUT_PRESS) sys_exit(0);
    sys_exit(1);
}
```

Each write submits one 40,960-byte RGB565 little-endian frame, with
tightly packed rows from the top left. For a 160×128 landscape surface the
stride is 320 bytes; for 128×160 portrait it is 256 bytes. Both sizes contain
20,480 pixels. The output rotation is a real transform of the fixed 128×160
panel, not a larger physical mode. Writes can replace an unpresented
frame. Closing immediately can discard the last frame. Nonzero partial or
oversized writes return EINVAL. There is no mmap or Linux ioctl compatibility.

The compatibility default for each framebuffer descriptor remains 160×128.
Use `SYS_DISPLAY_STATS` with `DISPLAY_STATS_INFO`, or SDK
`display_output_geometry()`, to query the active output. Configure an
explicit surface with:

    svc3(SYS_IOCTL, fb, FBIO_SET_GEOMETRY, DISPLAY_GEOMETRY(width, height))

`FBIO_GET_GEOMETRY` with argument 0 returns the packed width and height
of that descriptor; `FBIO_SET_GEOMETRY` returns 0 on success. Only
160×128 and 128×160 are accepted, other dimensions fail EINVAL. The SDK
`display_surface_geometry(fb)` negotiates the native output geometry and
returns it; it safely retains the old landscape ABI on older kernels.
Applications should check output dimensions after relevant input/wake
events, resize their layout when needed and render using their negotiated
stride. The resident TTY reflows retained text, scrollback, boot rows and
console overlays to the current output columns and rows. Its symbol picker
label can still truncate the last part of “OK/Back” at 21 portrait columns;
those keys continue to work normally. An output rotation never silently changes an open descriptor's
geometry or reinterprets its previous pixels. When the surface and output
differ, the kernel centers it with an aspect-preserving nearest-neighbor
fit (black bars as needed). Changing orientation repeatedly is lossless
relative to the retained source.

Within a compositor session, `WMIO_GEOMETRY` accepts the client PID and
returns the packed geometry of its currently published surface;
`WMIO_NEXT` damage coordinates and `WMIO_COPY` source rectangle bounds
use that geometry. `FBIO_GET_GEOMETRY` reports the negotiated geometry
for the next write; a client publishes the new pixels and their geometry
atomically on its next complete write, without an intermediate black frame. A change of output
rotation notifies the compositor through `WM_CHANGE`. For fullscreen
`WMIO_DIRECT`, matching native surfaces keep the exact dirty-row fast
path, without waking a compositor or copying a complete userspace frame.
Mismatched surfaces are fitted without cropping or stretching; the
original client backing pages remain untouched. A physical framebuffer
writer that matches the output retains the fast transform without an
extra full-frame copy; its original source is cached only before a
potentially lossy transition, a console switch or a direct client takeover.

Event-driven presentation is the default for a new physical owner. The
PiOS-specific `sys_ioctl(fb, FBIO_IMMEDIATE, (void *)1)` explicitly requests
it, also for a visible virtual framebuffer used by the compositor. Value 0
withdraws the request; a physical owner can choose the legacy periodic
policy. An output FPS cap and the actual hardware busy state still apply.
This is not a physical panel synchronization request or a per-frame queue.

Keep simulation steps independent of display submission. For an example
with interpolation, cooperative yields and fallback on older kernels, see
Breakout (source: `pios-repository/apps/breakout`).

## Ownership and input

Each device has an independent exclusive open. A second open returns
EBUSY. Spawned children do not inherit either descriptor. Closing fb0
schedules a console redraw. Closing input0 gives the keypad back to the
terminal. Process termination closes both if held.

Read an eight-byte [input_event](../include/pios/input.h) at a time.
INPUT_PRESS and INPUT_RELEASE carry the handset code from
[keys.h](../include/pios/keys.h) or a keypad character. INPUT_TICK is a
coalesced timer event generated by the input task every 40 ms even with
the LCD idle. Use unsigned differences of ms for elapsed time. The queue
retains 32 key changes. INPUT_DROPPED indicates overflow and tells the
app to clear held keys. The kernel detects a long Power press. Only the
owner of both physical input and /dev/wm0 can opt into INPUT_ROUTE_POWER
to receive INPUT_POWER on hold and release. Without that opt-in the kernel
keeps the local text confirmation. Virtual input cannot inject INPUT_POWER.

`INPUTIO_POLL` on the open input descriptor is nonblocking. It fills
`struct input_poll` with the current monotonic `now_ms` and, when the
return value is 1, one input event. A return of 0 means there is no pending
event; it still returns the clock. A negative return is an error.

## App-owned overlays

Open `/dev/overlay0` with `O_WRONLY` to publish an opaque RGB565 rectangle
without opening `/dev/fb0` or taking the keypad. The overlay works over the
console and over another app's framebuffer. The kernel owns composition;
the package owns what it draws. This device is available to the same
attached sessions as the framebuffer.

A single write is one complete update: a 16-byte little-endian
[`pios_overlay_frame`](../include/pios/overlay.h) header followed by exactly
`width * height * 2` bytes of RGB565 pixels, in tightly packed logical
row order. The rectangle must contain at most 2,560 pixels and fit in its
declared coordinate space. Version 1 uses the legacy 160×128 canvas,
format 1 and reserved 0; in portrait it follows the same centered fit as
a legacy framebuffer. Version 2 (`PIOS_OVERLAY_NATIVE_VERSION`) uses the
true output logical width and height and `reserved =
DISPLAY_CAPTURE_NATIVE(info.rotation)` (1 plus the expected quarter turn).
A stale rotation returns EAGAIN without publishing improperly positioned
pixels. A committed rotation hides a stale native overlay until its owner
submits a new one; legacy overlays are remapped from their retained
logical source. To hide without releasing the descriptor, write only the
header with all four geometry fields zero and valid version/rotation.
A zero-byte write is a no-op; malformed updates leave the previous image
unchanged. Updates can be coalesced before the next presentation.

There is one app overlay slot. A second writer gets `EBUSY`. The writer
descriptor is not duplicated or inherited and closes on exec. Closing or
exiting hides the overlay; stopping the owner hides it until it runs again.
An attached session may open the same device with `O_RDONLY` and query the
owner with `OVERLAYIO_GET_OWNER` (PID, or zero if free). The read-only
descriptor never reserves or alters the overlay. There is no alpha blending in either version. Screenshots include the displayed overlay.
See overlay-demo (source: `pios-repository/apps/overlay-demo`) for a standalone package
that draws over another app without opening its framebuffer. Run
`make check-overlay` to exercise that interaction in the ARM emulator.

## Overlay and capture

The kernel exposes display measurements through `SYS_DISPLAY_STATS`:
completed transfers of distinct game images, elapsed time between frames,
and display transfer timings. Draw callbacks and physical panel refreshes
are different measurements. The HUD package (source: `pios-repository/apps/hud`) reads
those measurements and draws through `/dev/overlay0`. The kernel contains
no HUD renderer or HUD on/off state. The screenshot app (source: `pios-repository/apps/screenshot`)
snapshots the last submitted image, including any overlay, without opening
the exclusive framebuffer. `SYS_DISPLAY_CAPTURE` takes destination,
40,960 bytes and flags. Flags 0 preserve the 160×128 legacy ABI (portrait
output fitted into that landscape canvas). Native clients query
`display_info` and pass `DISPLAY_CAPTURE_NATIVE(info.rotation)` with
flags 1 through 4 for 0°, 90°, 180°, 270° respectively. Native capture
returns the precise output logical dimensions and EAGAIN if rotation
changed before capture or a new frame has not been submitted yet.

The physical panel reported ID `0x7c89f0`. The SDK selects the profile
labelled Sitronix ST7735S BOE, 128×160. PiOS uses RGB565, two bytes per pixel
on the eight-bit parallel link. The controller also accepts RGB666 (three
transferred bytes per pixel on this link), but PiOS does not use that mode.
The scan timing estimated from the normal-mode register and the
[controller datasheet, §10.2.1](https://cdn.sparkfun.com/assets/9/0/2/5/8/ST7735S_v1.1.pdf#page=159)
is about 116 Hz nominal. It is not a measured panel refresh rate or a target
for application FPS.

### VITA IV LCDC presentation

Use `display` for the requested mode and `display stats` for the active
mode, cumulative submitted frames, RGB565 pixel count, hardware overlay
submissions and timeouts. Counters are unsigned 32-bit values since boot.
Compare differences over a measurement interval. Pixel counts exclude
command traffic, memory reads and writes. Changing the mode waits for
outstanding transfers to retire. The traditional `display MODE` command is
volatile; `display mode MODE` stores a requested mode for subsequent boots.
`display mode default` restores PIO.

`display info` reports physical and logical resolution, RGB565, rotation,
refresh only if physically verified, and the configured FPS limit.
`display fps 0` (or `unlimited`) removes the software cap; values 1–1000
set a conservative minimum interval between physical graphics submissions.
`display rotation 0` and `display rotation 180` choose portrait
128×160; `display rotation 90` and `display rotation 270` choose
landscape 160×128. The current output remains until the busy LCDC transfer
retires. Open application surfaces keep their existing geometry until
they negotiate a different one. All four settings persist
in the existing [display policy](display-idle.md) file; unsupported modes are
rejected. A physical scan refresh in Hz is separate from completed LCDC
transfers. VSync is reported unverified unless real TE/FMARK evidence exists.

| Command | Output path |
| --- | --- |
| `display pio` | Default, write changed spans by CPU |
| `display pio-full` | Write each changed scene as one full window by CPU |
| `display lcdc` | Full panel LCDC with software overlay |
| `display dirty` | LCDC bounding rectangle with software overlay |
| `display osd` | LCDC bounding rectangle with experimental OSD1 overlay |

The LCDC modes use two 32-byte aligned surfaces. The software compositor
saves pixels under the overlay until release. OSD1 instead reads a stable
copy of the rotated plane with a word-aligned pitch. Apps keep the existing
`/dev/overlay0` packet layout. Captures compose the last submitted plane
in software and cannot verify the electrical output of OSD1.

For a partial transfer, the driver includes old and new overlay bounds,
rounds the horizontal span out to pixel pairs and preserves the original
128-pixel image pitch. The physical 0x7c89f0 panel receives a new window
when its bounds change. Repeated full transfers reuse the window.
The SDK cleans the ARM cache before submitting pixels.

The display task checks both the hardware
completion latch and an idle parallel bus before retiring a transfer.
A busy controller owns its buffer. The next scheduler pass retries the
pending update, so repeated writes can replace an unsubmitted frame.
On this panel IRQ 22 acknowledges the LCDC DONE source and wakes the
display task. Bus-idle checks and buffer retirement still happen in that
task. The driver checks raw DONE on a 4 ms fallback if the IRQ has not
arrived. Only the first IRQ retirement is logged; no drawing, copying or
network work runs in the IRQ handler. The HUD and FMARK setup are unchanged.
Other panel profiles keep the line writer.
`FBIO_IMMEDIATE` requests the next available presentation, subject to the
configured output cap and transfer ownership. Apps can opt in to `FBIO_WAIT_WRITABLE` on their
open framebuffer before drawing again. The lower 31 bits of the argument
are a timeout in milliseconds (zero polls); `FB_WAIT_INPUT` also wakes for
key presses and releases. The return mask distinguishes `FB_READY_WRITE`
from `FB_READY_INPUT`. A key alone does not grant a write slot. This allows
one prepared frame behind the transfer in flight without changing the
behavior of existing framebuffer writes.

A screenshot represents the last submitted frame. The HUD counts when the
LCDC completion latch is observed, not when a new transfer starts.
Overlay-only redraws and timed-out transfers do not count.

The first completion is logged as `lcd LCDC first frame complete`. On a
100 ms timeout, the driver resets the LCDC before recycling the buffer,
invalidates the previous frame and switches to synchronous row writes.
The timeout is a recovery deadline, not a pacing interval. The existing
SDK initialization still waits for its initial clear before PiOS boots.
The runtime driver does not assume that the panel FMARK pin is wired.

`tests/scanout.c` checks ownership, timer wrap and timeout recovery.
`tests/lcdc.py` runs the ARM submission path with simulated registers
and injects completion. It cannot verify physical panel colors or timing.

### Physical PAN trials on 2026-12-20

Image `c552a859` ran uncapped on the VITA. Each HTTP sample fetched
1 MiB from Arch over IPv4 Bluetooth PAN. These are local measurements.
Only one game owns fb0 at a time. Each ran alongside a separate SSH
session driving the downloads.

| Scene | Mode | KiB/s |
| --- | --- | --- |
| Terminal | PIO | 174.1, 173.7, 173.2 |
| Torus | PIO spans | 66.2, 62.9 |
| Torus | LCDC damage | 62.4, 63.8 |
| Breakout Auto | PIO spans | 47.4, 47.6, 41.0 |
| Breakout Auto with software HUD | PIO spans | 44.0, 48.0, 45.1 |

In a separate test without downloads, full PIO kept Breakout open for
180.009 seconds. Counters advanced by 8,232 frames and 168,591,360
pixels, or 20,480 pixels per submission. An earlier attempt ended
with TCP peer FIN after 47.601 seconds and no HCI disconnect.

The first experimental OSD transfer timed out at uptime 461029 ms.
The driver reset LCDC and returned to PIO. The first two downloads in
this run reached 45.4 and 47.2 KiB/s. During the third, HCI reported
0x08 at 523490 ms, 62.461 s after fallback. The current and prior
mailbox service windows peaked at 11 and 12 ms. RX occupancy was 1/8
at the event. PAN returned at 545103 ms. This incident does not
establish a cause. The later PIO runs in the table completed without
another disconnect. The revised OSD code aligns both edges of each
RGB565 row and preserves neighboring base pixels. Physical results follow.

### Word-aligned OSD on hardware, 2026-12-20

The VITA booted image `2c255612`. The operator confirmed HUD colors,
position and legibility over Torus. In 184.245 s the same Torus PID
survived six local 1 MiB HTTP downloads at 59.9, 59.0, 62.4, 58.3,
58.8 and 59.0 KiB/s. SFTP readback of the test ELF and an existing
PNG matched their local copies. The final in-game sample showed
11,546 OSD submissions, zero display timeouts and no PIO fallback.

With Breakout Auto and HUD, two HCI disconnects (0x08) occurred on
the first download of each trial. In both cases BlueZ reported a
timeout. Mailbox service gaps in the last two windows were 11/11 ms
and 9/11 ms. Both samples showed RX occupancy 1/8. PAN recovered in
49.146 s and 29.291 s respectively. The latter sample showed 17,298
OSD submissions since boot with zero display timeouts.

With the same Breakout ELF and no HUD, HTTP progress stopped at 7%.
Arch retained the BNEP interface and reported the ACL connected.
ARP failed. This is distinct from the two observed disconnect events.
The local UI stayed responsive. After about 30 minutes, disconnecting
from Arch produced HCI reason 0x13 on the VITA. PAN returned 13.356 s
later without a reboot. Retrieved logs showed HTTP ETIMEDOUT and SSH
session loss. The cumulative TX queue peak rose from 8 to 21 (capacity)
and the full counter from 98 to 1,587. These counters cannot establish
whether saturation preceded the loss of traffic.

After reconnecting, three 1 MiB HTTP transfers without a game or HUD
measured 173.7, 174.3 and 174.5 KiB/s over PAN to the local Arch server.

A framebuffer descriptor's optional foreground keep-awake lease is described
in [display inactivity policy](display-idle.md#foreground-keep-awake-leases).
It does not alter presentation timing, dimensions, or global timeout settings.
