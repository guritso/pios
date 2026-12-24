# Vita IV keypad light

`light keys` or `light keys status` reads the keypad LED current sink's
enable and current control directly. It does not measure emitted light.
`light keys on` selects the original firmware's nominal brightness.
`light keys off` disables the sink. `light keys 0..6` selects an explicit
level: 0 = off; levels 1 through 6 select nominal total sink currents
0.9, 1.8, 2.7, 3.6, 4.5, 5.4 mA, respectively. For example, run
`light keys on` over SSH while a game owns the framebuffer or keypad.
There is no takeover of game input or boot-time change. Physical key
activity turns an off keypad light on at level 6, and turns it off five
seconds after the last release. Holding a key extends that interval.
Remote input does not light the keypad. No extra polling task or SD writes
are needed. Explicit light writes supersede the temporary automatic owner;
manually or externally enabled LEDs stay on until explicitly switched off.
`light LEVEL` still changes only the LCD.
`light` or `light status` reports the current requested LCD backlight
percentage (not measured luminance). At boot this is synchronized to the
loader's level, and subsequent API/console adjustments use the same value.

The SC6531E device specification §12.6 and §13.1.1.81 describes KPLED_OUT
and KPLED_CTRL at analog-global +0x140 (0x82001540; ADI offset 0x540).
Bit 11 is power-down, bits 15:12 select sink current. The chip goes up to
79.2 mA, but that is not evidence that this board's LEDs should use it.

The original Vita IV backup has board device 6 at flash offset 0x8c8ac:
no GPIO pin (0xffff), callback 0x20dcb (Thumb). At 0x20dca the callback
requests control 2 at 35% when on, zero when off. Control 2's original
descriptor (scatter record 2 at RAM 0x042b2ae0) has maximum 15, no range
table and callback 0x115c5. The stock conversion at 0x8f26 selects code
floor(35 × 15 / 100) = 5. The callback at 0x115c4 updates KPLED_CTRL;
it is separate from LCD/WHTLED (+0x13c) and VIBR (+0x144). This identifies
the stock control path, not an observed physical brightness measurement.

`SYS_LIGHT` keeps LCD levels 1..100 in r0; `LIGHT_DISPLAY_READ` (0x102)
returns the current requested percentage. For games and other applications,
the constants in `pios/light.h` are distinct r0 values; LIGHT_KEYPAD_READ
returns 0 (off) or the hardware current code + 1 (even if inherited above
the board's supported write range). LIGHT_KEYPAD_WRITE takes the level in
r1; returns zero on success. Writes preserve unrelated bits, reject levels
above 6, and verify readback. Unsupported targets return ENODEV; wrong or
missing ADI replies and unconfirmed writes fail rather than simulating success.

Physical validation, Vita IV on 2026-12-22: build 7afe899d booted at
13:46:09 local time. `light keys status` initially reported off; `light keys on`
reported level 6 on readback and the user confirmed visible keypad illumination.
`light keys off` then returned the hardware status to off. The nominal current
is documented rather than electrically measured.
