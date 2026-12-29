# Keypad illumination

`light` reports the **requested LCD** brightness; `light 45` changes only that backlight. The keypad LEDs have a separate control:

```sh
light keys status
light keys on
light keys 3
light keys off
```

`on` selects the board's stock level 6. Explicit levels 1–6 correspond to nominal total sink currents of 0.9–5.4 mA in 0.9 mA steps; 0 is off. These are electrical settings, not measured current or brightness. A command can be issued over SSH without taking input focus from a game.

If the keypad was off, a **physical** key enables level 6 until five seconds after the last release. A held key extends the interval. Remote input does not start it; the timeout does not turn off a manually enabled light. This control is independent of [LCD inactivity](display-idle.md).

[`SYS_LIGHT` operations](../include/pios/light.h) use `LIGHT_KEYPAD_READ` for the actual enable/current fields and `LIGHT_KEYPAD_WRITE` for levels 0–6. The [driver](../drivers/input/keylight.c) modifies only those fields in KPLED_CTRL (ADI offset `0x540`), verifies readback and returns an error on uncertain access. The tested VITA IV visibly lit at level 6 and read back off when disabled. The [ARM register fixture](../tests/keylight_arm.py) defines level and bus-error cases. On a clean public build it currently stops when the independent charger observer reads ADI offset `0x550`: the fixture expects only keypad offset `0x540`. This is not a successful end-to-end emulated run.
