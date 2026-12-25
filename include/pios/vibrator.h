#pragma once
/* SYS_VIBRATE: r0 operation, r1 argument, r2 reserved (zero).
 * STATUS returns VIBRATE_ENABLED | VIBRATE_ACTIVE flags; other operations
 * return zero on success or negative errno. PULSE returns immediately;
 * concurrent pulse requests return EBUSY until the previous pulse ends. */
enum { VIBRATE_STATUS, VIBRATE_PULSE, VIBRATE_STOP, VIBRATE_ENABLE };
enum { VIBRATE_ENABLED=1, VIBRATE_ACTIVE=2, VIBRATE_MAX_MS=1000 };
