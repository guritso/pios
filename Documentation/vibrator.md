# Vibration
SC6531E Vita IV, only. The stock board device 8 callback, 0x20de0 ->
0x8e56(3,70), scales 70% to 178 and programs ADI 0x82001544. See stock
reverse evidence in reverse-vita/energia/pmic-bateria.md. Datasheet
§13.1.1.82 defines voltage byte (1.2 V + 10 mV/code), LDO power down
bit 8, sleep power down bit 9. LoS-OS docs/VIBRATOR.md also identifies
this register and bit polarity, with a physical pulse on the E281
(different handset). PiOS uses the Vita-specific stock code 178
(2.98 V), never higher, preserving sleep and reserved bits. Voltage is
programmed and read back while disabled before activation.

`vibrate 300` requests one 300 ms pulse without blocking the caller.
Valid durations are 1–1000 ms; a second request while active returns
EBUSY instead of extending the pulse indefinitely. `vibrate off`
ends it immediately, `vibrate status` shows policy and verified LDO
state, and `vibrate enable|disable` controls opt-in policy. Disabled
pulses return EACCES. Policy is enabled by default, but no automatic
vibration occurs. The setting is persisted through the guarded FAT
replacement transaction in /etc/pios/vibrate.conf. A failed persistent
write returns an error rather than claiming the setting was saved.

Applications use SYS_VIBRATE (85), with the operations and flags in
include/pios/vibrator.h. All callers use the same generic driver.
Timeout runs in cooperative scheduler context, not an ADI IRQ; timing
is nominal and can be delayed by a non-preemptible kernel operation.
A failed off write is retried after 20 ms; boot and normal shutdown
attempt to turn the LDO off. A bus or total kernel failure cannot be
guaranteed safe by software alone. No gain adjustment or arbitrary
register write is exposed. Reading the enable bit does not detect the
presence or physical operation of the motor. ARM tests validate only
the modeled register and FAT behavior; a real pulse must be confirmed
on the Vita.
