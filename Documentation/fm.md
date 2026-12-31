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
Bluetooth must be off while it is owned. Initial calibration is still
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
