# PiOS display HUD

`hud on` enables the upper-right performance HUD in foreground graphics apps.
Use `hud off`, `hud toggle`, or `hud status`. It is off after boot and hidden
on the shell or when a graphics job is paused. It is a system display setting,
not a background process or a separate framebuffer client.

FPS counts distinct visible game images submitted to the LCD, over the elapsed
guest timer interval. Neither repeated copies of one image nor refreshes of
the HUD itself count. MS is the interval between the last two distinct images
and becomes unavailable when the scene stops updating. RAM is system RAM used,
reported in KiB. CPU is the foreground application's measured CPU share, not
GPU load and not a guess for the emulator. Emulator timings reflect the guest
presentation schedule, not the Arch window's redraw rate.

Build the catalog ELF with `make -C apps/hud` (`build/hud.elf`). It requires a
PiOS kernel with the HUD v1 ABI; the app reports a missing ABI on an old kernel.
Normal installation uses `pkg -Sy` and `pkg -S hud` once the ELF is published
in the package catalog.

### ABI

`SYS_DISPLAY_HUD` takes operation, user pointer and byte size. Operations are
`HUD_STATUS`, `HUD_ON`, `HUD_OFF`, and `HUD_TOGGLE`, defined in
`include/pios/display.h`. A successful result writes the 28-byte v1 structure;
flags distinguish enablement, foreground graphics, and measured app CPU.
Access requires a process in an attached shell session. The overlay is
composited after the app framebuffer in the normal line-mode display path.
