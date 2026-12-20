# Torus (the original Rosca benchmark)

`torus` opens the 160×128 Vita screen (over SSH, use `DISPLAY=:0 torus`).
It starts in the original unpaced **F** mode with **384** submitted triangles.
**2** toggles 384/576 triangles, **3** toggles F/normal **N**, and the right
softkey exits. N preserves the old 80 ms target interval. F has no software
frame cap: one render, then a cooperative yield to PiOS before the next.
It requires the realtime input/framebuffer ioctls in the current PiOS kernel.

## What the FPS label means

The renderer's own unchanged FPS counter counts its draw callbacks over a
trailing 1000 ms window. It may count identical images or images coalesced
before the LCD; it is not a count of distinct physical presentations.
The independent PiOS HUD measures distinct visible submissions instead.
Compare F/384 with the old F/384 mode, and note the different PiOS framebuffer
copy/scheduling overhead and any active extra HUD/streaming. This app
does not change display line mode, load DMA, or access device registers.

## Provenance and builds

`renderer.c` is a byte-for-byte copy of the earlier local
`pi-os/apps/torus.c` in this same project, SHA-256:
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
ARM guest. The check optionally compares full frames against the old VUIF
binary with `PIOS_LEGACY_TORUS_REFERENCE` pointing to a folder containing
`old.bin` and `harness.bin` (built from the prior worktree's original
`tests/torus_arm.c` using its `check-torus-arm` target).
