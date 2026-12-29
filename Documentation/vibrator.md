# Vibrator

`vibrate 300` requests one nonblocking 300 ms pulse. `vibrate off` ends an active pulse. Use `vibrate status` for the policy and read-back supply state; `vibrate enable` / `vibrate disable` persist the device-wide setting in `/etc/pios/vibrate.conf`. Enabled by default does not mean it vibrates automatically.

The [ABI](../include/pios/vibrator.h) accepts 1–1000 ms. A second request while active returns `EBUSY` instead of extending the pulse; a disabled request returns `EACCES`. [The driver](../drivers/power/vibrator.c) programs the board's nominal 2.98 V setting while the supply is off, verifies it, then enables the pulse without exposing an arbitrary voltage setter. The cooperative scheduler handles expiration; long kernel work can delay it. An unsuccessful off write is retried, and normal shutdown attempts to turn the motor supply off.

`make check-peripherals` includes [vibrator ARM tests](../tests/vibrator_arm.py) with modeled registers and FAT persistence. Reading the enable bit verifies a supply setting, not physical motion. No motor response on this VITA IV is established by these tests.
