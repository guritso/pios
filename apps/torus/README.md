# Torus (the original Rosca benchmark)

`torus` opens the 160×128 Vita screen (over SSH, use `DISPLAY=:0 torus`).
It starts in **F** mode with **384** submitted triangles. **2** toggles
384/576 triangles, **3** toggles F/normal **N**, and the right softkey exits.
N preserves the old 80 ms target interval. F has no fixed frame cap:
it waits for a free framebuffer slot before rendering, then yields to
PiOS after each submission. Key events can unblock a wait without forcing
another render. On PiOS releases that support realtime input and immediate
framebuffer writes but not slot waits, F uses the previous unpaced loop.

## What the FPS label means

The footer's **LCD** rate is the same one-second kernel sample the HUD
uses: distinct app frames whose display transfers completed. It does not
count a duplicate, a write still pending, or a background HUD repaint.
This measures updates to the LCD, not the panel's scan frequency.
Use `torus --draw-fps` to compare the original draw-callback rate while
keeping the same rendering cadence. The footer says **DRAW** in that mode
and on kernels without compatible completion statistics.
Compare F/384 with the old F/384 mode, and note the different PiOS framebuffer
copy/scheduling overhead and any active extra HUD/streaming. This app
does not change display line mode, load DMA, or access device registers.

## Provenance and builds

`renderer.c` uses the geometry, rasterizer and animation from the earlier
local `pi-os/apps/torus.c` in this project, source SHA-256:
`c6b5824ab657543be36042c69b127efdd5f4424e7612bf86fbe8b7a4c28c1de9`.
That file is untracked in the earlier worktree; its directory has no separate
license declaration. No public license for the renderer is inferred here.
The matching historical VUIF image (`TORUS_FAST_BUILD`) was rebuilt
byte-identically to its existing `build/torus-fast.bin` (SHA-256
`6edaa5424bdc957233bebbe22d99a7b03d27c6a28fad392803f4123b20e68ca9`).
The font matches that worktree's resident font byte-for-byte and is taken from
this project's existing vendored FPDoom under its included license.

`make -C apps/torus` builds the installable `build/torus.elf`.
After `make pan-test-build`, `make -C apps/torus check` runs that ELF on the
ARM guest. The check optionally compares the scene (excluding the new FPS
label) against the old VUIF
binary with `PIOS_LEGACY_TORUS_REFERENCE` pointing to a folder containing
`old.bin` and `harness.bin` (built from the prior worktree's original
`tests/torus_arm.c` using its `check-torus-arm` target).
