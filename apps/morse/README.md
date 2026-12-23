# Morse

Send a message using the physical keypad light via the PiOS light syscall.

```
pkg -Sy
pkg -S morse
morse OI
morse HELLO WORLD
```

Supports ASCII letters, digits and spaces. The timing unit is 200 ms: one
unit for dots, three for dashes, one between symbols, three between letters,
and seven between words. The application sleeps between transitions, then
restores the initial keypad-light level on normal completion or a detected
error. If interrupted, use `light keys off` to turn the light off.

Build with `make -C apps/morse`. Requires the KPLED driver. Package 1.0.0 was
installed on the Vita IV and `morse OI` completed successfully on 2026-12-22;
the register readback was off afterward.
