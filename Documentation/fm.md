# SC6531E FM bring-up

Run `make check-fm` for the register model and USB parser. Neither measures RF.

With the handset shut down and unplugged, run `pios-usb probe --fm`.
Connect while holding the boot key (1 on VITA IV). The isolated RAM image
uses the installed board profile, keeps the audio route closed and never
starts Bluetooth. Wait for the scan to finish before unplugging. The
diagnostic shuts down on unplug. This path does not install a kernel.

The scan requests 87.5 through 108.0 MHz in 100 kHz increments. The host
requires all 206 reported frequencies in order. Each character of the plot
represents one channel, scaled between the observed RSSI extrema. A flat
trace may indicate an unresponsive front end. Peaks alone do not identify
stations. The probe first adjusts the RC filter, measures DC offsets at five gain
settings and estimates IQ imbalance from the internal calibration signal.
Failure stops the scan (-6 RC, -7 DC, -8 IQ). No trims are persisted.
This does not calibrate the RSSI scale or establish antenna sensitivity.

The first physical scan, before receiver trimming and without a headset,
returned 206 matching channels, RSSI 196–201 and input power 397–402.
All 206 had SF set. SF is a seek flag and this was a tuning sweep, so
this result alone cannot establish the presence or absence of stations.

SC6531E device specification, chapter 8, sections 8.3.44–52
* RSSI_STS bits 7:0 give raw RSSI, bit 16 is seek failure, bit 17 indicates
  mono when set, bits 19:18 give pilot detection status.
* INPWR_STS bits 8:0 give input power. PILOT_STS and frequency offset
  are logged as register words. No absolute dBm conversion is assumed.
* IQ correction statistics do not establish access to a continuous IQ stream.

The 47 initial register values were checked against the VITA stock RAM
image at 0x042b3234. The SC6531 implementation in
[LoS-OS](https://github.com/kahurangitama/losos/blob/main/os/platform/sc6531/src/fm.rs)
was a reference for the RF interface. Do not call this diagnostic from a
running kernel. Shared RF clocks and audio need coordinated ownership first.

## Physical survey and experimental kernel interface

With a wired headset connected and receiver calibration enabled, the
first sweep returned RSSI 209–224 with a peak at 91.7 MHz. Both the
calibration and the headset changed since baseline. The individual
contribution of each is unknown.

The next sweep measured reference 243, target 235, code 61 and final
235. Codes 0–31 and 32–63 had similar counter curves. An earlier code
of 63 does not establish a fault. RSSI was 204–228. An upward hardware
seek reported 87.6 MHz. Digital ADC0 banks changed at 87.6, 91.7, 95.0
and 107.9 MHz. These tests do not establish that any station was audible.

The experimental PAN kernel exposes /dev/radio0 to local sessions.
The receiver is exclusive, close-on-exec and released on exit.
Bluetooth must be stable (off or working) before open. Keep its power
state fixed until close restores the shared clock settings. PAN coexistence
requires physical validation. Initial calibration is still
synchronous. Tuning and hardware seek run asynchronously. Pass a scalar
frequency in kHz to RADIO_TUNE, RADIO_SEEK_UP or RADIO_SEEK_DOWN. Poll
RADIO_STATUS with a writable struct fm_sample. EAGAIN means in progress,
1 means a completed seek without a station and 0 returns the measurement.
Tuning a frequency does not imply the presence of a station.

The experimental PCM path uses the same local process's /dev/audio0 for
the DAC clock. A radio read requests one 160-sample signed 16-bit mono
period via DMA, with the digital FM source selected. The app sends it
back to the PCM device after attenuation. The first trial uses 48 kHz
output. Source cadence, continuity and listening quality need validation.
The wired headset is only an antenna candidate. Playback uses the speaker.

## First physical listening test

USB RAM boot, wired headset connected, speaker selected at 25%, Bluetooth
off. The operator heard a station at 91.7 MHz and noise on the other
three test channels (87.6, 95.0 and 107.9 MHz). The previous 87.6 MHz
seek hit therefore did not predict an audible station in this test.
This confirms reception and speaker playback at one frequency. It does
not establish stereo separation, continuous sample rate, BT coexistence
or headphone playback. No NOR image was installed.

## Capture continuity experiment

The first listening run delivered 144,000 samples to the playback queue,
equivalent to three seconds at the selected 48 kHz. The DAC's independently
observed cadence covered 4,513 ms and 1,354 bank wraps. Equal accepted and
submitted sample counters are not proof of capture continuity. A 32 kHz
source is also consistent with the effective rate in that run; it remains
unmeasured.

The new capture path groups four 160-sample ADC requests per DMA block.
IRQ31 retires a completed 640-sample block and immediately arms the next
slot. Scheduler polling handles missed interrupts. Six slots occupy
two demand-allocated pinned 4 KiB pages; if the reader falls behind, the
oldest unread samples are dropped and counted. Only completed blocks are
exposed to the local owner. ADC gain, clocks, mux and the DMA route are
restored on stop; both pages are quarantined if DMA cannot be stopped safely.
The microphone and the existing speaker path retain ownership rules.

`RADIO_STREAM` returns a versioned snapshot: completion and delivered
sample counts, exact dropped ring samples, IRQ/poll completion counts,
elapsed time from the first completed block, fastest/slowest block times,
possible gaps (an unusually long interval, not an exact hardware loss
count) and error. The `audio status` report also shows known PCM padding
frames, including initial silence and the normal drain tail. Neither
counter proves that the ADC itself did not overwrite a bank.

Radio CLI 0.1.1 has a quiet capture-only measurement, an explicit output
rate, a conservative adjustable input gain and a three-block startup
prefill before software playback. System mixer gain remains applied on
the output path. The initial provisional output rate was 48 kHz. The physical probe
below establishes the 32 kHz default in Radio CLI 0.1.2.

    radio --probe 91.7
    radio --rate 32000 --gain 25 91.7

After a probe, choose the matching supported rate only if the measured
effective rate, block intervals and gap counters support it; do not mistake
a slow consumer or late IRQ service for the hardware sampling clock.
Physical A/B NOR state must remain untouched: use a USB RAM boot for
validation. No claim of continuous capture, output or Bluetooth
coexistence is made solely from the simulated regression tests.


### Physical capture measurement (2026-12-31)

USB RAM boot, headset connected, Bluetooth off. A quiet probe tuned to
91.7 MHz with the playback clock configured to 48 kHz reported:

    fm blocks=64 samples=40960 delivered=40960 dropped=0 irq=0 poll=64
    elapsed_ms=1260 min_ms=20 max_ms=20 possible_gaps=0 error=0

The 63 completion intervals span 1,260 ms, and all 640-sample block
intervals are 20 ms: 32,000 samples/s of effective captured PCM. No
software ring loss or unusual timing intervals were recorded. Scheduler
polling serviced all completions on this run; no claim of physical IRQ
delivery is made. The DAC independently covered 1,278 ms with 383 bank
wraps at 48 kHz. This explains the earlier 4,513 ms cadence for 144,000
samples much better than assuming 48 kHz source PCM. The probe submitted
zero PCM samples to the speakers. A separate 32 kHz playback listening
test is required to verify continuous sound and subjective quality.

### Matched-rate physical playback (2026-12-31)

After changing the application to 32 kHz, the 15-second listening test
at 91.7 MHz used 25% software input gain and 25% system mixer gain.
The connected wired headset served as the antenna candidate; output
continued to use the speaker. Capture accounted for every sample:

    fm blocks=750 samples=480000 delivered=480000 dropped=0 irq=0 poll=750
    elapsed_ms=14980 min_ms=20 max_ms=20 possible_gaps=0 error=0

The playback device independently reported 480,000 accepted and 480,000
submitted samples, no discarded samples, 1,514/1,514 DMA completions,
3,007 valid DAC bank wraps over 15,082 ms, and 2,240 padded frames (70 ms,
including startup silence and the drain tail). There were 1,414 DAC
DMA IRQ completions and 100 polled completions. FM DMA completions were
serviced by polling, not verified physical IRQ delivery. The exact
32 kHz capture cadence and matching DAC cadence establish effective
sample-clock agreement with no detected software capture/queue drops
in this run. They do not establish that the analog path was free of
noise, nor do they measure application CPU time.

Bluetooth was restored and PAN/SSH reconnected after the test. The test
kernel remained RAM-only. Radio CLI 0.1.3 adds an explicit `--wait`
option for a bounded acquisition retry while cooperative Bluetooth
shutdown completes; it does not change radio or Bluetooth policy.

The operator subsequently confirmed the speaker reproduction sounded good,
but the station had weak reception. The wired headset did not reproduce
audio; it was useful only as an antenna in this test. This is a reception
and separate output-route issue, not evidence of a DMA timing failure.

## FM with an established PAN connection

The first USB RAM test used 91.7 MHz, the speaker at 25%, the wired
headset as an antenna and repeated SSH sessions over PAN. The listener
reported clean reception after positioning the antenna. Over 60,381 ms
the original three-slot queue completed 1,930,880 samples, delivered
1,920,000 and dropped 10,880. There were seven possible timing gaps
and no reported DMA error. Ping sequences 360 through 602 all returned.
This exercises local playback with PAN, not wireless A2DP playback.

The six-slot USB RAM retest used the same station and script, with PAN,
ping and repeated SSH sessions. Volume changed from 25% to 10% during
the run. The listener again reported clean reception. The driver counted
3,007 blocks in 60,405 ms, 1,924,480 captured samples, 1,920,000 delivered
and 1,920 dropped. All 239 pings in the measured window (85–323) returned.
Possible timing gaps increased from seven to eleven, with a maximum block
interval of 78 ms. The reduction in reader overruns in these two runs
does not imply lossless capture or isolate scheduling from RF conditions.
