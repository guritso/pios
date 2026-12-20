# Breakout for PiOS

An independent ARM package using PiOS' 160×128 framebuffer and keypad event
devices. New games and restarts start with five lives. The current display
ABI polls controls without waiting and presents changed images on the next
scheduler turn without a frame-rate cap. It interpolates motion between
fixed 40 ms physics steps, so faster display refresh does not accelerate play.
On older kernels, the same package uses the traditional 40 ms display tick
and still starts with five lives. Actual frame rate depends on the hardware
and scene. It needs a PiOS build with /dev/fb0 and /dev/input0.

On the handset:

    pkg -S breakout
    breakout

From a remote shell, use `DISPLAY=:0 breakout` for the handset display.
The game is quiet by default. Add `--verbose` for device and exit diagnostics
on stderr. Run `DISPLAY=:0 breakout >/dev/null 2>&1 &` to keep the prompt.

Use 4 and 6 (press or hold) to move, OK to serve or advance, and the upper-right
key to exit. The emulator's left/right arrows also work. The upper-left softkey
toggles Auto. Manual and Auto use the same left/idle/right input, speed, bounce
physics and serve.

## Stages and capsules

Ten authored boards go from open silhouettes to fortifications with angled
approaches and narrow entries. Gray steel forms fixed barriers and is not
required for a clear. Gold armor has two hit points and visually cracks after
the first hit. Falling capsules vary; the board layout doesn't.

| Capsule | Effect |
| --- | --- |
| E | Wider paddle |
| F | Faster paddle |
| M | Three balls; losing one costs no life |
| P | Piercing through colored blocks; armor and steel still reflect |
| S | Slower ball movement |
| G | Guard that saves one missed ball |
| L | Extra life (up to five) |

Auto aims by simulating achievable paddle positions and prefers a line that
hits a breakable brick. It does not teleport, move faster or use a different
serve. `breakout --auto` plays automatically; `breakout --stress` does the same
with extra integer workload. Compare CPU usage with `top` in another Vita
session. Stress is a load generator, not a calibrated benchmark.

Build with `make -C apps/breakout`. After a kernel build,
`make -C apps/breakout check` runs the native gameplay tests and installs the
ELF in ARM emulation. `make -C apps/breakout publish` adds it to the bridge
catalog. If full, set `PIOS_REPLACE_LINKDATA=1` to unlist only the test fixture
and preserve its ELF and the previous manifest.
