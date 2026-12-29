# Local microphone capture

`/dev/audioin0` is an exclusive, read-only nonblocking input, **disabled at every boot**. On a compatible System package, enable it on the handset under **Sound & haptics → Microphone**. Permission and gain changes require a local session. Enabling permission does not power the microphone; opening the descriptor reserves it, and the first nonempty read starts capture. An SSH session cannot open/read it or enable access.

Capture is mono signed 16-bit little-endian PCM, 8 kHz by default. Select 8, 12, 16, 24, 32 or 48 kHz with `AUDIOIO_SET_RATE` before the first nonempty read. 44.1 kHz and stereo capture are not supported. Request whole samples; handle short reads and `EAGAIN`. The default input lane is 1; `MICIO_SET_LANE` (0/1) is a per-open, pre-capture comparison option, not a second audio channel.

## Ownership and diagnostics

- `MICIO_GET` through `SYS_AUDIO_CONTROL` reports version, permission, activity, rate, gain (0–7), owner PID, error and overruns. It never returns samples. A reserved descriptor need not be active.
- The capture descriptor cannot be duplicated, inherited or kept across exec. Disable, close, exit or loss of the eligible running owner stops capture. Re-enabling permission does not revive a revoked FD. A failed hardware stop/restore quarantines the capture backend until reboot.
- The driver does not save or transmit PCM. A local application explicitly given access can store the bytes it reads. The local speaker and microphone cannot use the analog codec at the same time; Bluetooth audio is separate.
- The ADC0 FIFO feeds an aligned 160-sample **kernel** DMA buffer, never a userspace pointer. The driver checks DMA completion and discards the initial 125 ms for settling; gain changes drop buffered data and restart settling. Overruns count observed discontinuities, not an inferred number of lost samples.

See the [ABI](../include/pios/mic.h), [driver](../drivers/audio/mic.c) and [DMA/codec setup](../drivers/audio/mic_hw.h). Independent work on [LoS-OS's SC6531 microphone](https://github.com/kahurangitama/losos/blob/main/os/platform/sc6531/src/audio/mic.rs) helped identify the common hardware path.

## Repeatable checks

`make check-mic` exercises the compiled ARM path with modeled registers: local/remote authorization, noninheritance, start-on-read, gains/rates, queue overflow, revocation and cleanup. To measure a real handset **with the local operator's consent**, build `make build/micprobe.elf` and run the [probe](../tests/mic_probe.c) locally. Press OK; the default probe compares two seconds of quiet with five seconds of speech. It reports only aggregate levels and discontinuities, not a recording. After an interrupted run, disable access in System or reboot.

On one VITA IV at 8 kHz, gain 7 and lane 1, the quiet window had 16,000 samples (peak 111, mean absolute 5); the speech window had 40,000 (peak 14,859, mean absolute 581). There were no reported drops and capture was inactive after close. This establishes a level response, **not** speech intelligibility, frequency response or studio quality. No private recording is needed to reproduce the procedure.
