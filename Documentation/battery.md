# Battery telemetry on the Vita IV

Run **battery** (or **battery status**) on the phone or over SSH. Apps can open
**/proc/battery** read-only and parse one newline-terminated key=value per row.
Each open takes one fresh snapshot. Partial reads, seeks and dup() work on
that same snapshot. The personal indicator policy below adds scheduled
samples and SYS_BATTERY. The telemetry driver never writes the charger
settings, protection thresholds or the raw drop counter.

| Key | Meaning |
| --- | --- |
| present | PMU battery presence contact (1/0). Not the charge level. |
| external | PMU charger-present flag. Does not prove current is flowing. |
| vchg_ready | External charging voltage ready. Not "battery full." |
| cv_low | Hardware low-current threshold indication during constant-voltage charging. Not a full/termination signal. |
| vbat_ov, vchg_ov | Raw battery and external supply overvoltage flags. |
| drop_count | Raw 12-bit VBAT drop **time** counter. No established conversion to events, duration, or cause. |
| adc | Median of up to seven freshly completed 12-bit battery conversions. A single sample is used as-is; two middle samples are averaged when the count is even. |
| adc_status, adc_samples | Acquisition result and number of fresh conversions completed. Normally `ok`, 7; `partial` means the four-millisecond per-attempt budget was reached after one or more conversions. No previous snapshot is reused. |
| adc_ref_was_on, adc_reset_retry | Whether the analog die's 26 MHz output was enabled before the request, and whether a timed-out, initially disabled and unowned ADC needed its one reset/retry. These are acquisition diagnostics, not a battery health test. |
| mV | Voltage estimate using the selected calibration. See the stock RAM comparison below. |
| estimated_pct | Voltage-based single-cell estimate, not a fuel or coulomb gauge. It may fall under game/radio load and recover afterwards. |

A field can be **unknown** independently of the others. Removing the battery
invalidates voltage/percentage, not the charger flags or the drop counter.
There is no invented zero on a bus error or invented percentage when plugged
in. Missing/disagreeing calibration still permits raw readings. The percentage
is suppressed on external power, on charger-ready/CV/overvoltage flags, or
outside the credible cell-voltage range. For the best estimate read the phone
at rest after disconnecting external power. Voltage is **not** state of health,
capacity in mAh, contact quality or charge current. An instantaneous loss of
power cannot reliably be logged by a device that has just turned off.

For an ADC failure, `adc_reg` identifies the failing ADI offset. The
`adc_initial_ctrl`, `adc_initial_irq` and `adc_initial_done` fields carry
the initial register values when available. `busy` means SW-RUN is set and
its completion is not signaled; `irq-owned` means the SW conversion IRQ
was already enabled; `in-reset` means the ADC module is held in reset.
None of those cases is cleared by force. Other results distinguish missing
or removed packs, failed ADI access or config readback, clear/conversion
timeouts, invalid rail-to-rail codes, and restoration failures. On a timeout
`adc_last_ctrl` and `adc_last_done` show the state observed before cleanup.

## Evidence and scope

* The project's SC6531E device specification (§5.2.6.1, §12.7, §13.1.1.88,
  .90, .106) locates AUXADC at 0x82001300, analog-global at 0x82001400,
  and the documented status fields. The ADI read reply must echo the same
  offset; a busy, missing or mismatched reply does not mean an absent battery.
* In the project's original 4 MiB Vita flash dumps (manifest in backup/),
  the Thumb routine at flash offset 0x2b384 takes the middle of seven
  channel-2, scale-0 readings. The voltage path calls it at 0x2ba58 and
  then uses the two-point linear converter at 0x2b204. This is the board's
  internal charger measurement path, not a guess based on a generic
  channel label. The ADC routines around 0x10f28–0x110c8 select, run,
  poll and acknowledge single conversions. Stock 0x11052 acknowledges
  SW-DONE before each trigger. A completed, masked result left by boot is
  not a new observation: discard its flag, wait for RAW to fall, trigger,
  wait for RAW to rise, then read DATA. An in-flight conversion or active
  interrupt owner is not disturbed. The driver bounds ADI and converter
  polling and allows four milliseconds per acquisition attempt. Its timeout
  uses the same 1 ms system counter as stock (0xf0d8, 0x8100300c);
  0x1107c checks for more than one elapsed tick.
* The original `ADC` descriptor at 0x8de48 names ADI and supplies callbacks
  at 0x2c6fe (module bit 5 in +0x408 and clock bits 5:6 in +0x40c) and
  0x2c752 (ADC-only reset). Stock ADC init 0x10f8c invokes both enable
  and reset. The separate stock `ADIE_CLK_26M` descriptor at 0x8dc18
  enables the analog die clock via +0x534 bit 8 (callback 0x2c378;
  specification §13.1.1.78). The driver borrows only this output-enable
  bit with its local gates while sampling, preserving XTL wait and
  deep-sleep policy. It never resets ADI itself.
* If the first conversion never completes, the driver retries at most once
  using the ADC-only reset (+0x414 bit 5). It only does this if the converter
  was disabled on entry, with no run, pending results, or enabled ADC IRQs.
  It will not commandeer an already enabled engine or clear another client's
  pending status. Each attempt is bounded; read/seek/dup reuse the snapshot
  without retrying. The borrowed register bits are restored before return,
  including after failures.
* This exact factory layout has redundant calibration at flash offsets
  0x3adc78 and 0x3bdc80: **3600 mV at 3008 counts; 4200 mV at 3504** in
  the supplied dumps. The driver reads the actual points from the identified
  stock flash on each new snapshot. It verifies the layout, live NV item
  0x18e header and size, adjacent markers,
  matching copies, references and sane raw span. Unknown layouts do not
  silently inherit those ADC numbers. Factory NV calibration is never written.
* Percent is **not** factory-calibrated: it interpolates the illustrative
  4.2 V Li-ion voltage/percentage curve provided with the request. It never
  uses charging voltage to infer a full pack. Although the stock backup also
  contains two 12-entry voltage tables, voltage thresholds alone don't prove
  their percentage mapping for this battery. No historical PiOS project,
  previous driver's measurements or borrowed calibration was used.

## Validation

Run make check-battery. Host tests read the stock NV fixture and inject
absent batteries, charger states, bad calibration, stale masked completion,
delayed acknowledge, missing reference, a cold sequencer requiring reset,
unchanged unrelated reset/clock bits, active IRQ owners, partial sampling, ADC saturation,
timeouts and mid-transaction failures. ARM tests run the resident applet and the
/proc file and exercise the actual hardware code with an explicitly
**simulated** ADI bus. The normal emulator has no battery and reports
unknown rather than posing as a charged phone.

Physical validation on Vita IV, 2026-12-22 (build c695aa83): with USB attached,
the driver reported present=1, external=1, ADC median 3180 and 3808 mV,
seven valid samples and no reset retry. After disconnect, external=0 and the
median was 3136–3137 (3755–3756 mV), giving a voltage-based estimate of 31%.
The raw VBAT drop-time count was 59 in both cases. The reference clock was
initially disabled and enabling it temporarily resolved the earlier conversion
timeout; the ADC reset retry was not needed. This validates sensing on this
device, not the accuracy of the estimated state of charge or its capacity.

## Personal full-charge reference

In System 3.1, open Battery on the local display after a normal full
charge. Disconnect external power, press OK, select Calibrate battery
and confirm. Leave the phone idle for one minute. The user identifies
the full charge. Stable voltage alone cannot distinguish it from a partial
charge. Restore default returns to 4200 mV and disables learning.

The ARM scheduler starts sampling after five seconds. Calibration needs
13 complete readings five seconds apart, all between 4000 and 4200 mV,
with at most 20 mV spread. Invalid readings, power flags and missed
intervals abort the attempt. These bounds are indicator policy choices.
After opt-in, a later observed unplug can raise the saved reference by
at least 10 mV using the same checks. Only manual calibration can lower it.

The FAT policy file /etc/pios/battery.conf stores four decimal digits
and LF. 0000 selects defaults. A failed save leaves the active reference
unchanged. Only the estimate above 3900 mV is rescaled to the new
endpoint. Factory ADC points, raw voltage and charging controls stay intact.
The local terminal can request BAT_CALIBRATE and BAT_FACTORY through
SYS_BATTERY. BAT_GET returns struct battery_info for display.

Up from Battery shows up to 16 one-minute discharge readings in RAM.
The time estimate extrapolates the observed percentage drop only after
five minutes without a voltage rise and at least two percentage points
of decline. It depends on load. The kernel logs warnings at 10% and 5%.
There is no new shutdown threshold.

## VITA IV USB charging observation, 2026-12-28

Over PAN, 514 consecutive 30-second samples with external power present
covered 00:14:26–04:30:56 local time. The PiOS estimate rose from 3243 mV to
3809 mV when cv_low first asserted at 00:53:26. The 436 samples from
then through the last connected reading ranged from 3808 to 3813 mV
(median 3810). The first disconnected sample was 3802 mV, then 3792 mV
after 30 seconds. This trace does not establish a full charge, battery
capacity, charge current or a corrected upper endpoint.

The SC6531E/SC6531M specification assigns standby handling to software
in section 12.3.2. Section 13.1.1.88 describes CHGR_STATUS bit 4 as a
threshold in constant-voltage mode. The sections give different current
fractions. Treat the flag as qualitative. The existing PiOS telemetry
does not establish that charging was terminated. Before changing the
gauge's range, separately verify the actual charger configuration, ADC
scale and termination behavior. Do not infer a regulator setting from
this trace.

With the cable removed, a follow-up sample at 04:34:39 read 3784 mV.
A second compatible supply produced 3812, 3810, 3810 and 3810 mV in
its first four samples (04:34:49–04:35:20), each with cv_low asserted.
This short comparison reproduced the plateau on both supplies. Neither
the actual cell voltage nor current was independently measured.

## Stock ARM replay and charger audit, 2026-12-28

Run locally with the original NOR and the physical December 23 stock RAM
capture. The tool checks both hashes and executes only the conversion and
curve lookup in Unicorn. It maps no peripherals. Keep dumps and traces private.

    uv run --with unicorn python tools/compare_battery.py --stock ~/Documentos/vita curve.csv > replay.csv

Both systems select ADC channel 2 (low seven control bits 0x62) and
normally take the median of seven conversions (stock 0x2b384, 0x1103e).
Matching channel selection does not independently verify the analog reference.
PiOS uses NV item 0x18e. Stock's live coefficients at 0x042b3900 instead
contain 3288, 4200, 1271, 1000 and source tag 2. The initialization path
at 0x1f952 uses the eFuse reader via 0x9eb6 and copies the calibration via
0x2b7ac. Stock 0x2b204 computes 4200 + trunc((adc - 3288) * 1271 / 1000)
in the observed range. These coefficients belong to this unit.

The table reuses the same physical ADC medians in both columns. The final
column runs 0x2b2cc independently per sample with previous percentage
cleared. It cannot reproduce the whole charging state machine or UI.

| Observation | PiOS mV | Stock replay mV | Curve % |
| --- | ---: | ---: | ---: |
| First sample | 3243 | 3470 | 0 |
| First supply, 436 CV samples, median | 3810 | 4066 | 90 |
| Two minutes unplugged | 3790 | 4044 | 88 |
| Second supply, five CV samples, median | 3810 | 4066 | 90 |

The first CV interval spans 4063–4068 mV in replay. The active table at
0x042b3920 reaches 100 at 4145 mV. The separate stock snapshot at
0x042ff444 contains 4066 mV and 90 percent during charging. It is not
a stock end-of-charge measurement.

Stock 0x2b634 configures constant current, fine and coarse voltage trim
and current selection. RAM holds fine code 37 at 0x042b38e4 and policy
values 4160 and 4210 at 0x042b3980. These are software inputs only.
Stock counts qualifying CV observations at 0x2b4fa and requests stop
at 0x2b528. The shutdown path uses 0x2b91a and 0x3f9ae.
The SC6531E manual sections 12.3.2, 12.3.6 and 13.1.1.85–88 describe
software standby, voltage calibration and control/status registers.
PiOS reads CHGR_STATUS at 0x8200155c. No equivalent charge management
was found in the normal boot path. Actual control register values remain
unknown. Read them passively and compare the ADC against independent
voltage and current measurements before changing any charging policy.
Do not map the 3810 mV plateau to full.

## Board-specific kernel profile

The default build uses NV. For this handset only, generate a private
header from the verified stock pair in a fresh output directory. The
generator checks all 4094 non-clipped codes against stock ARM instructions.
The runtime checks both NV copies and the expected reference codes. This
check alone does not identify a handset. Never distribute this profile
as a generic calibration.

    mkdir -p build-vita/profile
    uv run --with unicorn python tools/compare_battery.py --stock ~/Documentos/vita --header > build-vita/profile/cal.h
    make vita-kernel BATTERY_PROFILE="$PWD/build-vita/profile/cal.h"
    PIOS_ARM_BUILD=build-vita uv run --with unicorn --with pynacl python -B tests/battery_arm.py --stock-profile

On a valid voltage, adc_cal identifies stock-ram or nv. The percentage
curve remains the PiOS estimate. At 3182 counts the board profile yields
4066 mV and an unloaded estimate of 82 percent. External power still
suppresses that estimate. No personal full reference is imposed.

On physical ARM, explicit battery snapshots also read chgr_ctrl0 through
chgr_ctrl2 (ADI offsets 0x550, 0x554, 0x558). Individual failures report
unknown. CTRL0 bits 11..6 are the fine code, 5..4 the end-voltage selection
and bit 0 power-down. CTRL2 bit 1 selects CC mode. These are configuration
bits, not a measurement of current. The write allowlist is unchanged.

### Physical release 7, December 28

Transferred 1,036,012 signed bytes over SFTP, verified exact SD readback
and staged /sd/update.ab. A6 logged B pending at 35412 ms. On the next
power cycle B logged boot handoff confirmed at 4529 ms. With power
disconnected, A6 reported ADC 3118, 3733 mV, 27 percent. B7 reported
3117, 3983 mV, 71 percent using stock-ram. The percentage change is a
recalculation. CTRL0/1/2 read 0x400/0x00e/0x000 unplugged. These are
the documented reset codes, with fine code 16 and CC enable clear.

With the charger attached at 04:58:49–04:58:54, three B7 snapshots
reported external=1, vchg_ready=1, cv_low=1 and both OV flags clear.
ADC 3181/3181/3182 gave 4065/4065/4066 mV. CTRL0/1/2 remained
0x400/0x00e/0x000 in all three. The observed fine code differs from
stock's software input 37. Neither actual current nor termination was
measured. No charger control writes were performed.

### Source of the stock CV code

    uv run --with unicorn python -B tools/charger_trace.py ~/Documentos/vita

On the hash-pinned physical RAM capture, the variant at 0x042b18c4
is 0xa0002. NV item 0x190 at 0x042f33e4 has fallback 34 at +0x26.
Stock initialization 0x1fa40 calls 0xa04a for this variant. The logical
selector 0x12 maps through 0x2dcc6 to eFuse block 3. The path through
0x9b8c, 0x2de4e and 0x2e096 selects the block and reads 0x82002000.
0xa07c keeps the low six bits. Zero selects the NV fallback. 0x2b7a0
saves the result at 0x042b38e4 and passes it to 0x3fa0a for CTRL0[11:6].
0x2b63a uses the saved result again during charger initialization.

The saved value is 37. The replay runs the actual Thumb selector with
synthetic eFuse inputs, stubbing clock, read and charger hardware calls.
Only low bits 37 reproduce that result. This is an inference from the
stock initialization and capture, not an independent physical read of
the fuses. No universal trim can be derived from this device.

## Charger observation driver

Use `cat /proc/charger` and `dmesg`. The ARM scheduler samples at most
once per second, sharing an ADC acquisition with the five-second gauge
when both are due. The report is cached and immutable per open. Reading
it more often does not affect the timeout or CV count. The driver logs
transitions. Unsampled systems return unknown. Numeric -1 indicates an
unavailable field. Control registers are decimal here and hexadecimal
in the existing battery command.

- mode=observe means no charger control writes. state reports hardware
  observations. powered does not imply a positive net current. precharge-range
  describes the low-voltage startup range managed by hardware. cc-enabled
  reflects the CC enable bit. Only cv-low is directly indicated, not the
  complete CV phase. Standby denotes a set power-down bit.
- request and reason describe policy decisions only. A stop request does
  not establish that the cell is full or that the charger stopped. The
  timeout starts with observation of an active cycle, not cable insertion
  while the system was off. Read failures and missing batteries inhibit
  the policy. Faults latch until unplug. Neither temperature nor charge
  current is measured.
- The stock 0x2b4fa threshold is ten qualifying samples, even if interleaved.
  The stock profile at 0x042b3980 supplies 18000 seconds and 4160 mV.
  Unlike stock periodic forced power-down for measurements, this monitor
  never changes PMU state. It uses elapsed time rather than callback count,
  does not assume a stop occurred, and only proposes restart after observing
  standby following CV termination and a valid reading at or below the
  threshold. This conservative model does not implement stock fault recovery.
- Run `make check-battery` and the board-profile ARM test above. The MMIO
  test rejects any writes to charger controls. Physical verification must
  distinguish flags and proposals from measured current and termination.

### Physical release 8

B7 staged the signed image to A and the A trial confirmed at 4537 ms.
The passive driver reported offline, then powered, then cv-low. It
requested stop after ten qualifying observations at cycle_ms=16021.
Across 45 snapshots the trim remained 16, power_down=0 and cc_enabled=0.
Unplug returned the monitor to offline, hold, cv_count=0. No real charge
termination or physical recharge test was performed. The A8 display of
reason retained unplug during the beginning of a new cycle. The follow-up
source fix clears it and has host and ARM emulation coverage only.

### Physical eFuse confirmation, December 28

After a long reported charge, SSH over the Redmi showed 4066 mV, trim
16, CC_EN clear and CV_LOW set at 12:53:58. The device uptime was about
7 h 43 min. The duration of continuous external power was not recorded.
The first unplugged readings were 4057 and 4047 mV (81 and 80 percent),
then 4024–4045 mV. Stock replay at ADC 3167 gave 4047 mV and 88 percent.
There was no independent voltmeter or current measurement.

The optional USB RAM image read physical block 3 twice on 0x65620001.
Both low-six-bit results were 37, matching stock RAM. After reset the
high configuration nibble was 1, status 0. The first prototype rejected
this initial configuration before issuing a read. Preserve the inherited
read bits. Check the programming supply is disabled (ADI 0x4c4 bit 14),
issue only the literal READ command and restore the clock gate.
No NOR, fuse or charge policy programming is part of the diagnostic.

Use make check-trim-probe to build and test build-trim/pios.bin only.
Pass the private BATTERY_PROFILE absolute path to retain the board's
ADC calibration. The original diagnostic was RAM-only. Current PAN images use
the same read-only routine at boot, including NOR builds. The test target
does not install an image. A negative result indicates a failed read.

### Boot calibration and ADC4 telemetry

On a physical SC6531EFM_AB PAN boot the driver reads the six calibration
bits twice after board PMU initialization, before processes start. It
caches a match or an error for the boot. In /proc/charger, factory_trim
is the eFuse code, trim is the live CTRL0 setting, and efuse_error is
negative on failure. No fallback value is substituted and no charger
setting is written. The USB diagnostic on the physical handset established
37 versus 16. The integrated boot path has only been tested under Unicorn.

With external power ready and a valid battery acquisition, the monitor
borrows the same idle ADC for a separate seven-conversion median on
channel 4. It restores the mux and checks external status again. Explicit
reads do not advance either sampling loop. The adc4 field is the raw
median. The observer samples at its own one-second cadence and never
performs stock's forced charger-off sampling window.

The board-only estimate follows 0x2b226 and 0x2ba62. The numerator is
the stock ADC conversion times the selected factor times 241, divided by
576000 with integer truncation. The adapter type is unavailable to PiOS.
For stock configurations 450 or 600 with CC enabled, the driver infers
the factor from the corresponding CTRL1 field, as encoded by 0x3faf0.
stock_est_mA is an estimate under that assumption. stock_avg_mA uses
the eight-entry stock smoothing rule, seeded by the first valid reading.
Neither represents measured net cell current. Unsupported settings,
missing calibration, invalid conversions and loss of power invalidate
the estimate and history. A factor change reseeds the filter. Numeric
-1 means unavailable. The previously observed CTRL2=0 disables the
estimate even if the raw channel is readable.

Run the following with the local stock dumps. The replay executes actual
stock Thumb routines against synthetic register values. It does not
simulate battery chemistry, verify physical current or access hardware.

    uv run --with unicorn python -B tests/stock_charger.py ~/Documentos/vita
    uv run --with unicorn --with pynacl python -B tests/trim_probe.py build-vita

Use the board-profile ARM test above for the ADC4 path and make
check-battery for default NV calibration. Keep generic and private profile
builds in different output directories.
