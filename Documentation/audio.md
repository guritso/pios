# Native PCM playback on the Vita IV

PiOS exposes a single playback-only PCM descriptor at `/dev/audio0`.
The default format is signed 16-bit little-endian mono at 8,000 Hz.
Before the first PCM frame, select one or two channels with
`AUDIOIO_SET_CHANNELS` (0x4101) and 8/16/22.05/32/44.1/48 kHz with
`AUDIOIO_SET_RATE` (0x4103). Writes are nonblocking; a full queue returns
`EAGAIN`, and a successful short write consumes only the reported bytes.
The same descriptor works for applications, games, and media players.
Microphone capture uses the separate local opt-in, read-only
`/dev/audioin0` device; see [microphone capture](microphone.md) for its
privacy controls, format, limitations and physical validation. Configure
playback and capture policy from System → Sound & haptics; local analog
playback and capture cannot use the codec concurrently.

With Bluetooth audio off, opening the descriptor selects the internal
speaker. With a Bluetooth audio connection requested or connected it selects
A2DP; wait for `bt audio status` to report ready. An unavailable selected
Bluetooth connection fails the open. Changing the setting only affects a
subsequent open, not an already open stream. A disconnected A2DP stream
returns an error, never plays its remaining PCM through the speaker.
Close and let it drain before reopening on the newly selected backend.
Neither backend is selected by an application name or executable.

The physical # audio-icon key toggles system mute when the focused
input client owns PCM and has not reserved #. TTY text/navigation,
applications that reserve #, and Fn+# keyboard lock are unchanged.
Mute discards queued audio; already transmitted Bluetooth packets cannot
be recalled from the sink. `cat /proc/audio` captures the current routing,
mute, Bluetooth statistics, local codec/DMA statistics, and the cached
boot PMU outcome without performing new register probes. No diagnostic
ioctls, raw register setters, DSP loaders, or loopback devices are exposed.

## Internal speaker: physically confirmed solution

On the physical SC6531E Vita IV, DMA/playback had previously produced
only amplifier-power clicks. Tests established that the PCM samples
reached the digital SDM correctly, but the analog path remained silent.
The missing prerequisite was stock **boot-time A-die power/clock
initialization**, before any codec playback. This is not a DSP offload
problem, a new gain setting, an audio-file problem, or a fix to Bluetooth.

Credit: [kahurangitama](https://github.com/kahurangitama), author of the independent same-chip
[LoS-OS project](https://github.com/kahurangitama/losos), documented the real hardware
speaker breakthrough using a cold-boot analog group. That discovery was
decisive in resolving the Vita IV speaker failure. See its
[AUDIO.md](https://github.com/kahurangitama/losos/blob/d0b022e4725ba8e5a870c6407f658feaf345488e/docs/AUDIO.md),
[driver](https://github.com/kahurangitama/losos/blob/d0b022e4725ba8e5a870c6407f658feaf345488e/os/platform/sc6531/src/audio.rs#L446-L485)
and [AUDIO_LOG.md](https://github.com/kahurangitama/losos/blob/main/docs/AUDIO_LOG.md).
PiOS matched the relevant operations to this Vita's own stock firmware
boot trace and the silicon documentation, rather than copying full
register words or another board's PA route.

The physically successful PiOS candidate, SHA-256
`157e380a1540cc6a94667df48ab3018af886f512d5b3d5525401249adf295f3a`,
passed a real cold boot and reported the following 16-bit ADI readbacks.
The original normal-profile PCM, calibration and DMA path was unchanged.

| ARM ADI register | Cold before | After | Purpose / documented field |
| --- | ---: | ---: | --- |
| 0x82001408 | 008a | 00bf | MODULE_EN0, OR 00bf |
| 0x8200140c | 0000 | 00e7 | ARM_CLK_EN0, OR 00e7 |
| 0x82001410 | 000b | 000f | RTC_CLK_EN0, OR 000e |
| 0x82001534 | 0232 | 0132 | XTL_WAIT_CTRL, mask 0300, set 0100 |
| 0x8200151c | 0000 | 0020 | CLK32KLESS_CTRL0, set bit 5; never echo W1C bits |
| 0x820014c4 | 5000 | 5000 | LDO_CH_CTRL, bit 14 = efuse programming supply OFF |
| 0x82001478 | 003c | 004b | LDO_DCXO_REG1, 1.80 → 1.95 V in 10 mV steps |

Source: SC6531E/SC6531M Device Specification §§13.1.1.3–5, 13.1.1.31,
13.1.1.50, 13.1.1.72 and 13.1.1.78 (printed pages 911–914, 929,
940–941, 955–956, 959–960); watchdog control §5.13.5.2.3, pp.335–336.
The actual stock boot trace includes 15 writes 0x3d through 0x4b at
0x82001478, 0x1534 0100→0132, 0x151c 0→20, and 0x14c4 bit14 set.
The group was validated together: no individual field is claimed to
be the sole cause. No changes to PA gain or RF/DSP execution were needed.

The cold-boot transaction recorded `PASS writes=20 ramp=15 valid=7f/7f`.
An existing 8 kHz mono speech diagnostic contained 103,863 samples;
the physical driver accepted and submitted all 103,863, completed 655/655
paired DMA fragments, reported 102,057 nonzero values and peak 768,
with no playback error or mute. Audible speech was confirmed by the
physical device owner. The previous candidate with this same PCM
and route but without cold-init produced only clicks.

For production the exact masked prerequisite executes once, before
processes and Bluetooth provisioning, after the platform SDK has started
the raw timer and ADI bus. It is factory-board/calibration identified,
requires stable idle readbacks, rejects unexpected voltage or clock
fields, checks watchdog stopped before/after gate changes, preserves
unrelated fields and trims, and performs a bounded 2 ms dwell at each
monotonic oscillator ramp step. It never enables the efuse programming
supply. A stopped prerequisite blocks local PCM, not the operating
system or A2DP. It never repeatedly raises or lowers the shared rail.
The per-stream route does not undo these boot prerequisites.

The playback-only driver uses the stock Normal speaker route and
factory calibration, targeted resets and masked register ownership.
Both VBC DAC DMA request routes are checked for collisions. Each pair
of 160-sample/channel PCM fragments is submitted only after a measured
hardware bank wrap and paired completion, with cache maintenance for
the static aligned source. A missing or too-fast bank clock, error,
invalid route readback or calibration timeout stops the stream; a
failed DMA stop or restoration quarantines the local backend rather
than reusing uncertain resources. No microphone or ADC path is opened.
Mono is duplicated; stereo lanes follow physical DAC0/DAC1 rather than
asserting two speakers. At 100% the DMA lanes receive unattenuated S16 samples at every rate.
The stock analog Normal profile is unchanged.
44.1/48 kHz and the other documented DAC_FS_MODE rates are validated in
the ARM MMIO fixture here, not claimed to have passed an acoustic test.
On close the local driver drains remaining PCM and two zero banks
within 500 ms, with no new PCM accepted; shutdown aborts immediately.
When idle the scheduler has no audio MMIO work.

## Verification

`make check-audio` runs the ARM PMU readback and PCM tests, the routing
fixture, and the actual pinned Bluedroid SBC encoder with independent
libsbc decode. The physical adapter was validated separately as above.
The tests use synthetic device events and numeric in-memory fixtures;
they neither generate music nor establish acoustic output. The
production caller and compiled ARM SVC path are tested without device
or speaker access. The integrated image, SHA-256
`5c6911034d8ac41d656a911bc74141f2966116e4889887a30e82fe436d839a7f`,
was cold-booted on the physical Vita IV on 2026-12-25. The owner confirmed
audible speech through both the internal speaker and Arch A2DP sink, and
confirmed switching from Bluetooth back to the speaker without reboot.
The Bluetooth run submitted all 103,863 input samples, sent 2,482 RTP
packets (384,633 bytes) with no transport error or stall, and drained.
The local run submitted the same 103,863 samples, completed 657/657 paired
DMA fragments, and reported no error or mute. PAN SSH and screenshot SFTP
remained operational. The simulated SFTP test timed out; that is not a
passing emulator result. Other sample rates remain fixture-validated only.


### Playback settings

The resident `audio` command reads and changes the device-wide playback
settings independently of any PCM owner:

    audio status
    audio volume
    audio volume 50
    audio mute on
    audio mute off

The volume range is 0–100, with 100 preserving the input PCM amplitude.
Zero volume preserves playback timing and queue backpressure; explicit mute
retains the existing discard semantics. Linear fixed-point scaling is applied
once, as PCM is consumed, for the speaker or Bluetooth backend. For local playback, 25% now matches the old
100% digital amplitude. Analog gain and Bluetooth scaling are unchanged. Samples already delivered
to an output cannot be withdrawn.

Settings use the guarded FAT replacement protocol in
`/etc/pios/audio.conf` (canonical `volume=N\nmute=N\n` text). Missing or
invalid settings use 100% and unmuted. CLI changes are committed to storage
before applying; failed writes return an error without changing the setting.
The existing keyboard mute shortcut applies immediately and persists after a
500 ms debounce; storage errors are logged.

Applications can use `SYS_AUDIO_CONTROL` (90) with the operations defined in
`include/pios/audio.h`, without opening `/dev/audio0`. GET operations require
zero arguments; SET operations accept the value as the second argument and
zero as the third. The selected output is reported independently of the active
or draining route; Bluetooth connection control remains `bt audio`.
