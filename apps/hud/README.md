# PiOS display HUD

The HUD is a userspace package. Start it from an attached PiOS shell
with `hud on &`, then open a game. Use `hud status` for readings,
`hud off` to stop it, or `hud toggle &` to turn it on as a background
job if off. Without `&`, `hud on` runs in the foreground until
Ctrl+C or `hud off` from another session.

Closing the owning shell removes the HUD. It is hidden when no graphics
app is active and uses neither `/dev/fb0` nor the keypad, but it holds
the single `/dev/overlay0` slot while enabled. Stop it before using
another overlay app. `hud off` will not stop a different overlay
program. When running a renamed copy, use the shell's `jobs` and
`kill %N` to stop it.

The compact display shows FPS, interval between completed frames,
system RAM in KiB, and measured app CPU where available. FPS counts
completed transfers of distinct visible scene images; duplicate scenes,
overlay-only changes, and timed-out transfers do not count. It is not
the panel scan frequency. Emulator values describe the guest display,
not the host window. The HUD checks visibility every 200 ms, and refreshes
its readings at most once per second. It sends only changed overlays.

Build with `make -C apps/hud` (`build/hud.elf`). Version 2 needs PiOS
with the userspace overlay ABI. To test on ARM, build a PAN test kernel,
Breakout and the overlay demo, then run `make -C apps/hud check`.

## Interfaces

The renderer sends one RGB565 packet to `/dev/overlay0`. The read-only
`SYS_DISPLAY_STATS` interface reports scene and transfer counters;
its timing operation includes all LCD transfers, including overlay-only
updates. The owner-query ioctl is non-owning. The package rechecks the
overlay PID and the executable's known basename before signaling it;
this prevents accidental stops, not impersonation by a same-named app.
