# PCM playback

Applications write signed 16-bit little-endian PCM to `/dev/audio0`. The default is mono, 8,000 Hz. The first open selects the backend: the internal speaker by default, or Bluetooth A2DP if requested. Wait for `bt audio status` to report ready before opening an A2DP stream. Changing the requested output does not reroute an open descriptor. If Bluetooth disconnects, writes fail; the driver does **not** play the rest through the speaker.

On PiOS:

```sh
audio status
audio volume 50
audio mute on
audio mute off
cat /proc/audio
```

`/proc/audio` reports requested/active route, mute, transport counters and the cached analog power-up result. Volume 0–100 scales samples as they are consumed: 100 preserves input amplitude; zero preserves queue timing. Mute instead discards queued data; packets already sent to a Bluetooth receiver cannot be recalled. Settings are persisted under `/etc/pios/audio.conf`; a failed CLI save does not apply the change. The physical `#` mute shortcut is available to a focused PCM owner that has not reserved the key.

## Application and hardware interfaces

Use `AUDIOIO_SET_CHANNELS` (1 or 2) and `AUDIOIO_SET_RATE` (8, 16, 22.05, 32, 44.1 or 48 kHz) before the first PCM frame. Writes are nonblocking: retry after `EAGAIN`; advance only by the byte count returned for a short write. On close, allow the backend to drain before reopening on another route. [Control definitions](../include/pios/audio.h) and [descriptor routing](../drivers/audio/audio.c) are shared by games and players.

The [local driver](../drivers/audio/local_audio.c) feeds paired 160-sample/channel DAC banks by DMA; mono is duplicated. Stereo samples on separate DAC lanes do not imply the handset has two speakers. Playback and [microphone capture](microphone.md) cannot own the local analog codec at the same time. [A2DP](a2dp-audio.md) is independent of that codec.

## Local PCM periods

The SC6531E standard DMA channels 3 and 4 use fragment requests. Each
VBC request transfers 160 samples per lane. The driver cycles between
two pinned pages, grouping one, two or four fragments per period depending
on the rate. The standard channel format lacks hardware address wrap
(SC6531E device specification §5.7.4.2). IRQ31 retires the active period
only after both channel completions, then arms the prepared period.
Only the scheduler fills and cleans the inactive page. It also processes
pending completions when IRQ delivery was delayed by kernel work.

The stream allocates two pages for DMA and one to four pages for the
software queue on first write. The queue holds at least 64 ms with the
supported formats. A normal stop releases all pages. If the DMA pause
cannot be confirmed, the driver retains the DMA pages to prevent reuse.

In `audio status`, `period` counts frames per full period, `irq31` and
`polled` count paired completions handled through each path. `partial`
counts nonempty short periods padded before close, including short effects.
The VBC cursor is sampled separately. Its `fast` counter is a diagnostic
of observed wrap intervals, not a count of lost samples.

On this board, digital DMA completion alone did not establish audible sound. The driver requires a one-time, board-checked [analog power/clock initialization](../drivers/audio/boot_pmu_stock.h) before using the factory Normal speaker path. Failure keeps the local backend unavailable, not the entire OS. Credit to [LoS-OS's SC6531 audio work](https://github.com/kahurangitama/losos/blob/d0b022e4725ba8e5a870c6407f658feaf345488e/docs/AUDIO.md) for identifying the cold-boot dependency.

## What was verified

Speech at 8 kHz mono was heard on one VITA IV through **both** its speaker and a paired Linux A2DP sink, switching back to the speaker without reboot. The local run accepted 103,863 samples, completed 657/657 paired DMA fragments and reported no PCM error; these counters support, but do not replace, the listening check. Other accepted rates have register-model coverage, not individual acoustic validation.

`make check-audio` runs ARM register tests, a host routing fixture and an SBC encode/decode fixture (requires libsbc development files). `make check-peripherals` also exercises persisted volume/mute behavior. Neither command plays audio on a handset.

### Physical run on layout 2, kernel 1.0.3

The signed test image booted and confirmed in B with 1.0.2 retained in A.
At 25% speaker volume the same local Pingo input produced 359,760 samples
at 24 kHz (PCM fingerprint 4046363474) on both versions. On 1.0.3 all
719,520 interpolated samples reached the DMA submission path, with
1,127 paired completions (65 in IRQ31 and 1,062 in scheduler context),
no partial periods before drain and no reported error. The observed
cursor interval sum changed from 17,123 ms to 14,850 ms for 14,990 ms
of source audio. This sum excludes rejected intervals and is not a
wall-clock measurement.

Breakout Auto at 8 kHz closed with 20,992 samples submitted and no
queued or discarded frames. All 3,241 paired transfers completed (2,614
by IRQ31) with zero driver errors. Counts include silence between cues.
The audio allocation in /proc/memstat dropped from 12 KiB to zero after
drain. These counters do not measure audible distortion.
