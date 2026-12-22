# Slalom

A 160×128, native ARM/Thumb canyon racer for PiOS. Six original courses run from the warm hills of Solstice to the tighter slalom in Verdant. Every missed gate adds two seconds to your time; racing through the gates builds speed. The game lives in this package, not in the kernel.

## Play

Install from a configured signed package repository with microSD staging:

```sh
pkg -Sy
pkg -S slalom
slalom
```

Run directly from the phone's graphical terminal. For a remote shell, explicitly select the physical display with `DISPLAY=:0 slalom`.

- **4 / 6:** steer. The directional control also accepts tap inputs.
- **OK** (or **5**): skip the short starting countdown, boost at cruising speed, or move on to the next course after finishing.
- **Left softkey:** switch between manual and automatic steering. The pilot uses the same steering and acceleration limits as you.
- **Right softkey:** exit. A short red-key release is handled by the OS.
- `slalom --course 1` … `slalom --course 6`: pick a course. `slalom --auto` starts the automatic pilot; the two options can be combined.

## The ELF and its atlas

`make -C apps/slalom` builds `build/slalom/slalom.elf`. Publish this whole file as package **slalom**, version **1.0.1**. Do not strip or truncate it afterwards: beyond the loadable ELF segments is an application-owned resource atlas with a 24-byte footer. All package bytes are covered by the repository's ordinary integrity verification. The old unsigned bridge's 128 KiB format is not suitable for this package.

The ARM9 projects and fills real 3D triangles using integer fixed-point math. The terrain and gate slabs are drawn in depth order; back-facing ground triangles are culled. The hovercraft is separate mesh geometry and banks with steering. Each course has its own 256×64 RGB565 panoramic horizon and 832 terrain cross-sections. The six panoramas and 4,992 cross-sections (heights, materials, course centre, gates) account for 516,096 bytes. Only the active panorama and a four-page terrain cache are kept in memory, alongside the 40 KiB framebuffer. The content needs no appended zero-filled filler or generated binary tracked in Git.

On firmware with immediate framebuffer presentation, rendering has no fixed FPS limit. The race still advances on a 40 ms simulation step; the camera and steering are interpolated between steps. Older firmware falls back to tick-based rendering.

## Isolated tests

`make -C apps/slalom check` tests the atlas structure, full races in all six courses with address/undefined-behavior sanitizers, plus actual ARM execution. The latter uses the project's existing `build-pan-test` ARM image and gateway: a disposable local signer, localhost-only HTTP server, and fresh temporary FAT16 image drive a real signed PAN install, local shell launch, input, frames, direct asset reads from `/bin/slalom`, and exit/display restoration. Captures are written to `build/slalom/preview-solstice.png` and `build/slalom/preview-verdant.png`. This test does not access a physical Vita.
