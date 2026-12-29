# Vita IV real-time clock

`date` reads the battery-backed SC6531E RTC, rather than inferring the
calendar from time since boot. `date -s 2026-12-22 13:45:00` sets the
four hardware counters and prints the value read back after confirmation.
A single argument with `T` or a quoted space is also accepted.

The values are local civil time, with no UTC offset or time-zone database.
The hardware carries no timezone. PiOS uses the stock day numbering; it
cannot infer what zone a previously stored clock represented. The RTC has second resolution. A physical Vita needs neither an
SD card nor a network connection to read it. The kernel does not reset it
at boot. The optional `timesync` user service (source in `pios-repository/apps/timesync`)
can compare it with an NTP server in the background after boot.
To set it from the host clock when wanted:

    ssh root@ADDRESS "date -s $(date '+%F %T')"

The value is sampled on the host before SSH connects; connection latency is
not compensated. This copies the host's local time, not a time zone. There
is no automatic daylight-saving adjustment. If timesync is enabled, use
the same fixed offset as HTTPS to keep UTC conversion consistent.

The counters retain their value while the RTC supply (RTCVDD) is present.
Removing the battery can lose the time. The counters have no intrinsic
“this calendar is correct” bit: a reset can look like 1980-01-01. Seeing
that date is a reason to set the clock, not proof that the clock is synced.
Setting the time also changes what the original firmware will read. No
alarm is disabled, cancelled, rewritten or rescheduled; as on any clock,
changing the time may change when an existing alarm becomes due.

## Hardware evidence

- The project's SC6531E Device Specification, §5.12 (Table 5-17 and
  programming guide) and analog peripheral address map, place the RTC at
  0x82001180. Table-local offsets must be rebased at the actual block.
  Second/minute/hour/day are +0/+4/+8/+0x0c. Counter updates are
  +0x10..+0x1c; pending counter acknowledgements are raw bits 8..11 at
  +0x34, cleared by writing those bits to +0x38. The manual recommends
  double-reading and notes the ~125 ms hardware update time. §13.1
  documents the RTC module and clock gates (bit 1 of ADI 0x408/0x410).
  We check their actual state and do not change them.
- In the Vita IV's extracted **stock** `ps.bin`, code +0xdab0..+0xdae2
  uses the ADI read helper for precisely these four counter registers;
  +0xda1e..+0xda42 uses the four counter-update registers. No addresses
  or calendar constants were taken from a previous PiOS project.
- The retained day counter is not a Unix day number. Stock code
  +0x886c → +0x84dc → +0x83c8 converts that raw register using the
  reference date at +0x8bb98: 01 01 bc 07 (day 1, month 1, year
  0x07bc = 1980). The inverse (+0x856e) starts at year 1980 and
  subtracts one from the day of month; +0x864c accepts 1980..2099.
  The little-endian maximum date following the reference is 31 Dec
  2099. PiOS preserves this range and Gregorian leap rules.

## Interface and failure behavior

`SYS_CLOCK` in `include/pios/clock.h` is a calendar interface for apps.
READ fills the fixed-size structure. SET takes a validated calendar,
begins an asynchronous update and returns a positive ticket. POLL returns
`-EAGAIN` while the counters settle. The applet sleeps between polls;
the kernel never spins for the 125 ms hardware settling interval. SET
is not a privilege boundary on this single-user OS. Read-only code paths
issue ADI reads, not writes to analog hardware. There is no arbitrary
register write API.

A read requires two matching tuples, valid fields and matching ADI
response addresses. Bad bus data, inactive gates, a missing ACK and
invalid dates are errors rather than a Unix-epoch or build-time guess.
A successful set requires all four fresh acknowledgements *and* a
coherent matching readback. An I/O failure after the first shadow write
can have partially applied: re-read before retrying. Alarm/charger/trim/
scratch and IRQ enables are never programmed by this driver.

FAT timestamps use this same clock and FAT's two-second granularity.
If it cannot be read, the pre-existing legacy bridge wall-clock fallback
still applies when it has a recent explicit synchronization; otherwise
FAT retains its previous unknown-time behavior. The ordinary Unicorn
preview lacks a hardware RTC and `date` reports ENODEV there, rather
than passing off the workstation clock as hardware. The register-level
test explicitly models RTC and ADI on the real ARM code; it cannot
validate battery retention on physical hardware.

    make check-rtc

## Physical validation

On 2026-12-22, build afc37460 read the Vita IV hardware clock as
2019-01-01 00:31:22. After explicitly setting local time to
2026-12-22 13:01:59, a read at 13:02:27 matched the Arch clock. The subsequent
USB boot of build c695aa83 at 13:08:23 retained the setting: a read at
13:10:16 matched the current local time. This demonstrates adjustment,
advancement and retention across a power-off/reload with the battery attached;
retention after removing the battery has not been tested.
