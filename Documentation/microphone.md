# Vita IV microphone capture

## User-space ABI

`/dev/audioin0` is an exclusive local-session, read-only, nonblocking
character device. PCM is interleaved signed 16-bit little-endian mono.
The default rate is 8000 Hz; documented ADC_SRC_N multiples of 4000 Hz
support 8, 12, 16, 24, 32 and 48 kHz. Other values, including 44.1 kHz,
are rejected. `AUDIOIO_SET_RATE` (0x4103) selects the rate before the
first nonempty read. `AUDIOIO_SET_CHANNELS` (0x4101) accepts only 1.
Read a whole number of samples. A read returns bytes available, a short
read, or EAGAIN; it never blocks graphics or input. The input has no
playback, write, loopback, or remote recording interface.

`SYS_AUDIO_CONTROL` (90) uses the shared audio control syscall.
The mic operations and fixed-width 32-byte `struct pios_mic_info` are in
`pios/mic.h`:

| op | arg1 | arg2 | purpose |
| --- | --- | --- | --- |
| 0x4120 MICIO_GET | output pointer | 32 | read-only versioned status |
| 0x4121 MICIO_ENABLE | 0 / 1 | 0 | stop/revoke, or permit local opens |
| 0x4122 MICIO_GAIN | 0..7 | 0 | factory PGA step; default 7 |

Version 1 fields are `version, enabled, active, rate, gain, owner,
error, overruns`. All are uint32_t except signed error. Error is zero or
negative errno. The getter never reads microphone samples. It reports
unavailable hardware as ENODEV, failed PMU/route as EIO. Settings can
read this struct without opening the mic. `owner` is the PID holding the
capture descriptor (zero if unowned); `active` reports actual capture,
not permission or descriptor ownership. `overruns` counts observed
discontinuities: each block with dropped queue data or a late hardware
completion counts once; exact lost samples during delayed polling are
not inferred from wall time.

## System settings

On a compatible kernel, open **System → Sound & haptics → Microphone** on
the local handset. Enable access explicitly only when needed; turning
access off revokes any outstanding capture. The input gain control sets
PGA steps 0–7. Capture details report the kernel's active state, rate,
owner PID, error and discontinuities. An unsupported or failed capture
backend is not shown as working hardware. System does not open or read
the microphone and does not create recordings. Settings do not persist
permission across reboot. The diagnostic I2S selector described below
is specific to an open capture descriptor, not a global setting.

## Privacy and ownership

The microphone is disabled on every boot; it is not a service.
Only an actual local TTY session or its local descendants may change
permission/gain or open/read the input. Enabling permission does not power
the mic. A successful open reserves the device, and the first **nonempty
read** starts the hardware. No background discovery, idle sampling,
file creation, monitoring, or transfer occurs. An opened input cannot
be duplicated or inherited through a spawn/fork/exec, nor can its
mandatory close-on-exec be cleared. The descriptor also checks the local
session at read time; loss of its owner/session or job stop terminates
capture.

Close, owner exit, disable, or shutdown stop ADC delivery and DMA, clear
retained PCM and revoke the descriptor as appropriate. A revoked
descriptor cannot silently start after the user re-enables permission:
it must be closed and explicitly reopened. If hardware restore/stop
fails, capture is quarantined until reboot; no DMA destination is
reused or accessible to apps. No kernel code stores a recording or
transmits it. Applications that deliberately read PCM can decide how to
use it, as on any microphone interface. Gain changes during capture
drop old queued data and the first 125 ms of the changed signal.
An ADC-only stream excludes a local analog playback open/drain, and vice
versa. The independent A2DP transport is not reconfigured. Full-duplex
local analog playback and capture are not implemented.

## Hardware basis and implementation

The original Vita's reverse-engineered factory code identifies ADC
power/control at stock offsets 0x43850, 0x43a06, 0x43a18;
analog PGA bits [8:6] of 0x82001398 at 0x43a3a; and the bit 1
switch at 0x820013a0 at 0x43aae. These operations match real
microphone capture on the same SC6531E SoC described in the
[LoS-OS mic driver](https://github.com/kahurangitama/losos/blob/main/os/platform/sc6531/src/audio/mic.rs)
and [ADC DMA implementation](https://github.com/kahurangitama/losos/blob/main/os/platform/sc6531/src/audio/fm.rs).
Credit to that project for independent same-chip physical evidence.
The Vita's own exact common factory calibration and guarded PMU boot
prerequisite are reused from the physically proven local speaker
driver, not a whole peer-board register dump.

SC6531E/SC6531M datasheet §6.7.5.2.3, .7, .8 (printed pp.617,
619–620) defines the sole physical VBC ADC0 FIFO at 0x82003008 and
enable 0x82003018 bit 11 / VBC run bit 15. ADC1 FIFO is reserved.
§6.7.5.2.30–31 (pp.635–636) documents input mapping 0x82003080
and ADC gain 0x82003084. The stock snapshot used selector 0; the PiOS
physical comparison established a level response with selector 1, now
the per-open default (see below). DAC loopback is disabled and ADC
digital gain uses unity 0x1818.
§11.5.2.7 (pp.847–848) gives the 4 kHz ADC SRC unit.
§11.5.2.1/.3 (pp.842,844–845) provides analog ADC input selection,
ADC enable bits, IIS 24-bit format.

The VITA recording assert on 2026-12-26 showed AUD_TOP_CTRL=0xf,
DIG=0x3e, B=0xbf80, B+0x10=0x3d8d, B+0x14=0xc8c0,
B+0x18=0x1d2 (gain 7), B+0x1c=0x1800, B+0x20=0x1002,
B+0x24=0x2f00. The current capture driver powers both codec halves,
clears DAC banks and keeps speaker switches disconnected. It checks
the shared power fields before enabling bias and restores them on stop.
The assert is a snapshot, not an initialization trace. The original
VBC control was 0x8200, with 20-sample banks. PiOS retains its tested
ADC0 DMA request and 160-sample banks for the capture transport.

DMA request 9 is routed to free one-based channel 5 at 0x20101100
via 0x20102020. The source is fixed VBAD0, halfword destination
increments into a static aligned 160-sample buffer in kernel PSRAM;
0x50100140 is the same-chip ADC capture fragment encoding.
Each one-shot fragment must have raw completion and a disabled
channel before the CPU invalidates its cache and reads it. No user
pointer is ever a DMA destination. The channel/route and masked
codec bits are restored after a bounded stop; a competing route or
foreign active output is not modified. No completion for 250 ms,
sustained impossible completion cadence or DMA error terminates
the stream. Normal polling performs no audio MMIO when mic is closed.
Samples pass through a simple fixed-point DC removal filter; the
first 125 ms are discarded while bias settles.

## Validation

`make check-mic` runs the actual ARM code with synthetic MMIO,
including explicit local authorization, denial to a real remote TTY,
mandatory non-inheritance, no capture on enable/open, all six rates,
capture route and DMA destination checks, settling/gain, bounded
ring overflow, normal revocation, foreign PA and DMA rejection,
calibration/no-completion timeout and DMA stop quarantine.
Speaker/A2DP regressions remain separate. The synthetic ADC sentinels
never reach audio hardware. Successful physical microphone capture on
another SC6531E board is evidence of the register mapping, not acoustic
proof on this Vita. The handset results below independently verify level
response and a saved PCM waveform; they do not establish intelligibility.

For a physical check, execute the opt-in local `micprobe.elf` helper
(`make build/micprobe.elf`). Press OK locally to confirm. If access was off, the probe enables it
for the check and disables it on normal exit. After an interrupted probe,
check permission in System or reboot to reset it. It reads 2 seconds of quiet,
prompts the owner to speak, then reads 5 seconds of speech. It displays
only sample count, peak and mean absolute level plus discontinuities;
it stores no recording and does not play anything. A meaningful
increase during actual speech, expected counts, and zero error or
unexplained discontinuities establish real input; otherwise inspect
the summarized state rather than claiming sound is captured. Close
returns active=0. Disable mic in System after the check. Do not run
the probe unattended or via a remote session.

### Historical recovery experiments

The previous physical lane and shared-power runs delivered 40,000 samples
per phase with almost no variation during speech. DMA completion alone
does not establish microphone reception. An earlier candidate raised both ADC
gates (APB + 0x1c4 bits 4:3) after reset and common calibration, following
the ordering in LoS-OS fm::connect. It also preserved the Normal low mixer
setting (0x12 at 0x82001398 bits 5:0) alongside the microphone PGA.
That profile left DAC power off and failed the physical speech test.
The later stock-derived power profile and I2S lane 1 gave the level
response below. The individual contribution of each profile change
has not been isolated.

Use a System build with microphone controls compiled against current headers.
The older stand-alone probe used syscall 84, now GETUID. Rebuild it too.

### Lane comparison

The stock snapshot had VBC+0x80 set to zero. With PiOS ADC0 DMA this
setting returned zero peak for 16,000 quiet and 40,000 speech samples
on the handset, with 23 reported discontinuities. The current driver
default is lane 1. The `MICIO_SET_LANE` (0x4123) ioctl on the local capture
descriptor accepts 0 or 1 before the first nonempty read, allowing
comparisons without another USB boot. This is a serial input selector,
independent of the mono channel count. Each open resets the selection to 1; no global lane
setter is provided.

### Physical VITA IV, 2026-12-26, build 70e22c9

With the stock-derived power profile, default PGA 7 and I2S lane 1,
the local t5 probe at 8 kHz reported 16,000 quiet samples (peak 111,
mean absolute 5) and 40,000 speech-window samples (peak 14,859,
mean absolute 581). Drops=0, active=0 after close. Screenshot taken
after exit. This confirms level response only. The probe itself did not
save a waveform to assess intelligibility. Lane 0 had given zero peaks
in the prior run.

### Separate SD capture, 2026-12-26

A separate local capture through `/dev/audioin0` saved
`/sd/m06be44/voice1.pcm` on the card. File length was 80,000 bytes
(40,000 samples of signed 16-bit little-endian mono PCM, 8,000 Hz,
5 seconds). Offline sample analysis found a peak of −7.88 dBFS,
RMS of −27.21 dBFS and no digitally clipped samples. This is evidence
of recorded PCM with varying sample values, not an assessment of
intelligibility, noise, or acoustic quality. The sample is private;
only summary measurements are documented and no audio is committed.
