# Local userspace compositor

PiOS can run a compositor on the physical VT. The kernel retains RGB565 surfaces and routes keyed input. The optional Desktop package decides what to show, the keybindings and window layout; it uses fullscreen windows, not overlapping decorations, a GPU or Wayland. Without a compositor, a graphical program can own the display directly. See [local graphical login](local-session.md) for the boot target.

## Acquiring the seat

The local server must own writable `/dev/fb0` and readable `/dev/input0` **before** opening `/dev/wm0` read/write. `DISPLAY=:0` alone does not confer that ownership; remote sessions cannot claim the compositor control handle. Spawn clients in their own process groups (`SPAWN_NEW_PGROUP`). Their normal framebuffer/input opens resolve to virtual endpoints so they need not link a compositor library. A client in the server's group is rejected. The server owns physical input/output for its session; Fn+OK remains a local console escape.

A retained window costs ten 4 KiB pages for 20,480 RGB565 pixels, plus metadata and the app's own memory. Input-only endpoints allocate no video pages. The window count is bounded by available memory, not a promised fixed number. Closing the server or a required physical device revokes its clients, releases retained pages and hangs up attached groups. A later server does not inherit stale descriptors. Authorized physical capture/overlay still see the final composed scene: this is a display protocol, not a privacy boundary between apps.

## Protocol

[`wm.h`](../include/pios/wm.h) specifies the wire structures; [`windows.c`](../drivers/video/windows.c) implements them.

| Operation | What it does |
| --- | --- |
| `WMIO_WAIT` | Wait for `WM_CHANGE`, `WM_DAMAGE` or `WM_KEYS`; 0 polls, UINT32_MAX waits indefinitely. Periodic synthetic ticks alone do not wake it. |
| `WMIO_NEXT` / `WMIO_GEOMETRY` | Enumerate client PIDs/revisions and cumulative damage; query the last published logical surface dimensions. |
| `WMIO_FOCUS` / `WMIO_KEY` | Select a client (0 selects the server UI) and deliver key events only to that focus. Focus loss drops held-key state. |
| `WMIO_COPY` | Copy a checked RGB565 rectangle (stride in pixels). Cover the entire pending damage box to acknowledge it; a partial copy leaves it pending. |
| `WMIO_DIRECT` | Delegate fullscreen presentation of the focused client to the scheduler without giving up seat ownership. Copying that delegated surface returns `EBUSY`. Focus change or physical framebuffer write ends delegation. |
| `WMIO_SIGNAL` | Signal a client process group belonging to this session; the server cannot signal its own group or unrelated jobs with this handle. |

Repeated writes coalesce damage; there is no frame-per-write queue. Under direct presentation, matching native geometry uses dirty rows; a mismatched surface is fitted without changing the client's pixels. A compositor can copy retained surfaces instead when drawing its own UI. The output FPS cap and scanout ownership still apply, and availability of a write slot is **not** proof of panel refresh.

`make check-wm` exercises a real ARM userspace server and clients on an emulated board/disposable FAT card, checking focus, damage, waits, revocation and page reclamation. The [ARM fixture](../tests/wm_arm.py) is not a physical frame-rate or latency measurement; see [presentation and capture](display.md) for those distinctions.
