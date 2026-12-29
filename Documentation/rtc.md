# Battery-backed real-time clock

`date` reads the handset's SC6531E RTC, not uptime or the workstation clock. To set local civil time, for example:

```sh
date -s 2026-12-22T13:45:00
date
```

The supported range is 1980-01-01 through 2099-12-31, in one-second steps, with Gregorian leap years. There is no built-in timezone or daylight-saving conversion. If copying another clock, use the intended local time. Setting the RTC changes the counters the stock system would also see. The driver does not rewrite alarms; changing the clock can still affect when they become due.

No microSD, network or time service is required to read the RTC. PiOS does not reset it at boot. A date of 1980-01-01 is representable after loss of RTC supply, **not** proof of synchronization. The tested handset retained a manually set, advancing clock across a power-off/reload with the battery attached; removal of the battery was not tested.

The [application ABI](../include/pios/clock.h) exposes `SYS_CLOCK`: READ obtains a coherent date; SET starts an asynchronous update and returns a ticket; POLL returns `-EAGAIN` until completion. The [driver](../drivers/rtc/rtc.c) checks clock/module gates and requires two matching counter tuples. A set requires fresh acknowledgments for all four counters plus matching readback. After a partial update error, re-read before retrying.

[FAT timestamps](../fs/time.c) use local RTC time rounded down to two-second resolution. Only the legacy bridge can supply the time fallback on ARM if the RTC cannot be read. The ordinary emulator reports `ENODEV` for `date`. The [ARM register-model fixture](../tests/rtc_arm.py) specifies leap-day rollover, set/readback, FAT and alarm-preservation cases. **Current test limitation:** on a clean public build, `make check-rtc` stops before these checks finish: its ADI fixture does not model the charger's read of offset `0x550` (`KeyError: 1360`). This is a test-model error, not evidence that the handset RTC failed.
