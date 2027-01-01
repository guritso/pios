# Display, framebuffer and input

The VITA IV tested here returned panel ID `0x7c89f0`, selecting the [BOE ST7735S 128×160 profile](../vendor/fpdoom/fpdoom/lcd_vita_iv.h). A landscape terminal does not change the native panel: 90°/270° rotate it to a logical **160×128**; 0°/180° yield **128×160**. PiOS sends RGB565 over an eight-bit link, two transferred bytes per pixel. An application's FPS, completed LCD transfers and the physical panel refresh rate are different measurements. The latter is not verified here.

```sh
display info
display stats
display rotation 90
display fps 30
display mode dirty
```

`display info` reports output geometry, rotation, cap and whether refresh/VSYNC are known. `display stats` reports active mode and cumulative frame/pixel/OSD/timeout counts; compare deltas. `display fps 0` removes the cap. `display MODE` selects a **volatile** output path; `display mode MODE` persists it on a healthy card; `display mode default` restores PIO. See [display policy](display-idle.md).

| Mode | Pixel submission |
| --- | --- |
| `pio` (default) | CPU writes changed spans. |
| `pio-full` | CPU writes a full window for a changed scene. |
| `lcdc` | Controller transfers a full frame, overlay composed in software. |
| `dirty` | Controller transfers a damage rectangle, overlay composed in software. |
| `osd` | Controller transfers a damage rectangle and a separate experimental hardware overlay plane. |

## Drawing from an ARM app

The [Sky example](../usr/app_sky.c) uses the [userspace helper](../usr/graphics.h) and [framebuffer ABI](../include/pios/display.h). With the demo catalog available, install/run it in PiOS using `pkg -S sky` then `sky`. Helpers expect `DISPLAY=:0` (set on the local shell; a remote shell can use `DISPLAY=:0 sky`). This selects the handset display, not remote graphical forwarding. The kernel checks session/device ownership separately.

1. Open `/dev/fb0` for writing; use `display_surface_geometry(fd)` to negotiate the current output. Legacy FDs default to 160×128. `FBIO_SET_GEOMETRY` accepts only that size or 128×160; an open FD keeps its negotiated size across output rotations.
2. Draw in top-left row order in **little-endian RGB565**. Each nonempty write must supply exactly 40,960 bytes: 320 bytes/row in landscape or 256 in portrait. A complete write publishes pixels and their geometry together. A different output aspect is fitted/centered, not cropped.
3. Use `FBIO_WAIT_WRITABLE` before drawing when replacing an unpresented frame would be wasteful. It returns `FB_READY_WRITE` and optionally `FB_READY_INPUT`; a key alone is not a write slot. `FBIO_IMMEDIATE` requests event-driven presentation, still subject to the cap/busy hardware. A successful write queues pixels; closing immediately can discard the last frame.
4. Open `/dev/input0` independently for events. Each [input_event](../include/pios/input.h) is eight bytes: type, key and wrapping millisecond timestamp. Press/release edges share a 32-entry queue; clear held-key state after `INPUT_DROPPED`. Periodic ticks coalesce at 40 ms. `INPUTIO_POLL` returns the current clock even with no event.

Both physical endpoints are exclusive; open failure (`EBUSY`) is not a geometry error. Under a [compositor](display-server.md) the same paths yield client-specific virtual endpoints. PiOS does not implement Linux framebuffer ioctls or mmap.

## Overlay, capture and physical scanout

`/dev/overlay0` accepts one [16-byte header](../include/pios/overlay.h) plus tightly packed opaque RGB565 pixels (at most 2,560 pixels). A header with zeroed geometry hides it. Only one writer may own the overlay; it does not take the framebuffer or keypad. Version 1 uses the legacy landscape canvas; version 2 uses current output coordinates with the expected rotation. A stale native rotation returns `EAGAIN` rather than placing pixels incorrectly.

`SYS_DISPLAY_CAPTURE` snapshots the **last submitted scene**, including overlay, not light measured from the panel. Flags 0 preserve the 160×128 layout; native capture uses `DISPLAY_CAPTURE_NATIVE(info.rotation)` and can return `EAGAIN` if rotation changed. Only an authorized caller can capture. See the [local screenshot shortcut](keypad-console.md).

For the tested panel, the LCDC driver retains ownership until both controller completion and parallel-bus idle. IRQ 22 wakes the display task; there is a 4 ms poll fallback. A 100 ms timeout resets the LCDC and falls back to synchronous CPU writes before recycling the buffer. On one physical Torus + HUD run, the operator confirmed overlay color/placement; 11,546 OSD submissions were observed with zero display timeouts. This does not establish the scan refresh rate or behavior on a different panel.

[Rotation](../tests/rotate.c) and [scanout ownership/timeouts](../tests/scanout.c) have host fixtures; [geometry/capture](../tests/display_geometry.py) and [LCDC submission](../tests/lcdc.py) have ARM register-model tests. `make check-overlay` covers app coexistence when its companion package sources are installed.

### Foreground PTY launches

A client that opens a window as the foreground job of a focused PTY can
request activation. The window manager reads WMIO_ACTIVATION on WM_CHANGE.
The request is consumed once. The kernel checks the foreground process
group and the ancestry of the launching terminal both on open and on read.
Closing the window or changing focus cancels a pending request. The window
manager decides whether to honor the request and where to return on close.
A background job or unrelated PTY cannot request focus this way.

A graphical camera client must wait until its own window has focus.
A foreground CLI capture without a graphical window can still use its
local terminal's authority. A remote session cannot open the camera.
