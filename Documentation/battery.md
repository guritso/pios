# Battery and charger telemetry

On the handset or over SSH:

```sh
battery status
cat /proc/battery
cat /proc/charger
```

Each open of `/proc/battery` takes a fresh snapshot; seeks/partial reads on that FD reuse it. `/proc/charger` is **cached** from the scheduler's observer (at most once per second). Reading it more often does not advance its state. Neither interface changes charger settings.

| Field | Interpretation |
| --- | --- |
| `present`, `external` | Pack contact and external-supply detect, not capacity or net charging current. |
| `vchg_ready`, `cv_low`, `vbat_ov`, `vchg_ov` | Ready, constant-voltage low-current indication, battery/input overvoltage flags. `cv_low` alone does not mean “full.” |
| `adc`, `adc_status`, `adc_samples` | Median of up to seven fresh 12-bit conversions. `ok` means seven; `partial` means only part of the sequence completed. An old value is not passed off as new. |
| `mV`, `adc_cal` | Terminal-voltage estimate from verified NV points, or an optional board-specific stock-RAM profile. Missing calibration is not a zero-volt reading. |
| `estimated_pct` | Interpolated unloaded voltage estimate. It is suppressed on external power, uncertain/fault states or implausible voltage. It is **not** a coulomb gauge. |
| `drop_count` | Raw 12-bit drop-time count; no established event, time or cause conversion. |

The [ADC driver](../drivers/power/battery.c) reads channel 2, checks ADI responses and borrows/restores clock and ADC state. It does not take over an active conversion or IRQ owner. Check `adc_status`, `adc_reg` and the initial/last register fields when a sample is unavailable. Facts can be unknown independently: charger detect may still be readable when cell voltage is not.

## Charger and indicator policy

`/proc/charger` explicitly says `mode=observe`. `state` describes observations; `request`/`reason` report what a policy **would** do. For example, ten qualifying CV-low samples can produce `request=stop` without stopping or proving termination of physical charging. `trim` is the live control field; `factory_trim` is the model-gated, twice-read eFuse value, not a value applied by PiOS. The [trim reader](../drivers/power/charger_trim.c) does not program eFuses. `adc4` is a separate input; `stock_est_mA` and its eight-sample average are conditional estimates for matching stock settings, not measured net cell current. `-1` denotes an unavailable numeric field. See the [observer](../drivers/power/charger.c).

The optional [gauge policy](../drivers/power/gauge.h) adjusts only the displayed percentage. After identifying a normal full charge yourself, disconnect power and choose **Calibrate battery** in a compatible System package. It needs 13 complete samples, five seconds apart, 4000–4200 mV with no more than 20 mV spread. A partial charge can also be stable; stability is not independent evidence of fullness. The saved reference affects the curve only above 3900 mV. Restoring defaults returns the 4200 mV endpoint. Neither option changes charging limits, factory calibration or measured voltage.

## What was verified

On one VITA IV using its own stock-derived profile, external power yielded ADC 3181–3182 (4065–4066 mV estimated), ready and CV-low set, without a percentage. A separate read-only diagnostic read factory trim 37 twice while the live control field was 16. Do not copy either value into another board or infer current, capacity, temperature or safe charge termination from them; no independent meter was used.

The [host gauge](../tests/battery_gauge.c) and [charger policy](../tests/charger.c) fixtures work without a handset or a dump:

```sh
D=$(mktemp -d)
cc -I. -Iinclude tests/battery_gauge.c -o "$D/gauge" && "$D/gauge"
cc -I. -Iinclude tests/charger.c drivers/power/charger.c -o "$D/charger" && "$D/charger"
```

`make check-battery` also compiles the ARM driver/app and runs [NV and ADI tests](../tests/battery.c); that target expects the original private board fixture and is not a clean-checkout hardware test. The optional per-board calibration is not distributed. Live NOR updates have a separate conservative [power check](../drivers/power/battery_internal.h); display estimates do not override it.
