# VITA IV camera identification

The stock camera stack has SP0821 and GC6153 descriptors. The isolated
USB RAM identity diagnostic (`--camera`) checks only the fixed documented
identification registers, never writes sensor register values, and
performs no capture, arbitrary bus scan, NOR writes or SD writes. The
GC6153 physical result and separate first-frame diagnostic are below.

## VITA-specific evidence

The factory PS and reconstructed USER/RW images identify the following
control path. These are local analyses of the handset's own firmware;
no firmware executable bytes or proprietary camera tables are distributed.

- SP0821 descriptor at 0x042bafe4, GC6153 at 0x042bb244. Seven-bit
  addresses 0x43 and 0x40. ID reads 02=9c twice or f0=61/f1=53.
- Power callbacks at 0x7e414 and 0x7e68c. The descriptor arguments to
  0x67c24 are (2,2,2) and (4,2,2). Executing just that stock function
  in Unicorn with voltage/rail calls intercepted (no device access)
  confirmed both request 2800 mV on regulators 30 (CAMA) and 31 (CAMD).
  The RW voltage table at 0x042b5b5c and 0x042b5b90 maps to ADI
  0x8200143c/0x82001488, 0xa0 for 2800 mV, 10 mV/step. Both power
  gates are bit 0 (active-low) at 0x82001438/0x82001484.
- Board GPIO map at 0x8c89c has logical 0x16 assigned to GPIO52
  (active-high power down), but logical 0x17, the alternate reset
  callback, is absent. GPIO53 belongs to logical 0x18, not that reset
  callback. Do not drive it. Stock CCIRRST pad is also absent from
  the pinmux table. Do not switch it to GPIO.
- The four required stock pad values at 0x8c000124/130/134/138 are
  0x2008, 0x2074, 0x2000, and 0x2014. SDK pin_init additionally sets
  bit 21 on MCLK when ANA_LDO_SF_REG0 bit 9 is set. The first physical
  guard stopped safely on that expected readback. Probe now checks this
  condition independently in the ADI register. Probe checks these and refuses
  mismatches; it never changes pad mux. The sensor clocks requested are
  24 MHz SP0821 and 12 MHz GC6153. The stock source table at USER
  0x0836f2d8 and routine 0x66524 give the 48 MHz source selector 2,
  dividers 1 and 3 (division by 2 and 4), and enable bit 12 in
  0x8b000040. Stock PD sequencing: SP0821 high, power/clock, then low;
  GC6153 low/high/low with the stock delays after powering.
- I2C selector 0x6651e returns controller 0. USER 0x082a9d6a turns on
  gates 0x80000008 through the APB set alias; base 0x86000000.
  The stock 26 MHz input clock at 0x964 and divider calculation at
  0x7f748 give 0x004a0032 for nominal 100 kHz. The stock command path
  at 0x7f3e6/0x7f4d6/0x7f5e6 uses START, write address, write register,
  STOP, START, read address, read with NACK, STOP. Only the sensor
  register index is written, never a value. Each command and retry is
  bounded; no IRQ handler is installed.

The probe checks both supplies are powered off and the I2C controller
is idle before taking ownership. On completion it powers off the
supplies, restores their original voltage selection, restores the
GPIO52 bit and clocks, and restores saved idle bus configuration.
The error status distinguishes a completed ID mismatching or no ACK
from a board guard, and separately reports restoration failure.
A previous I2C transfer's transient status is not restored.

## Build and run

    make check-camera-probe
    make usb-probe-v2 VITA_BACKUP="$HOME/VITA-IV/20261215-165233"
    pios-usb probe --camera

Connect a powered-off VITA IV while holding key 1 only after the host
prints its ready instruction. Wait for the final CAMERA diagnostic.
Unplug after the host has stopped. The RAM diagnostic requests power-off
on cable removal through the existing probe path. No flash operation is
necessary. If the board guard rejects the initial state, inspect the
reported pad, bus and rail snapshots before altering the allowlist.

The host test uses a simulated controller with either candidate, missing
device, permanent timeout, already-owned bus and failed PMU write. It
checks the fixed address/register transactions and restoration of
owned bits. These are model tests, not a physical sensor result.

## Physical sensor result (2026-12-31)

The VITA module is **GC6153**, confirmed on two independent isolated RAM
boots: SP0821 address 0x43 NACKed, GC6153 at 0x40 matched both ID
registers (f0=61, f1=53). A diagnostic guard first stopped before
touching power because the SDK applied its documented SF-LDO pad bit.
After accounting for that bit, both physical probes identified the sensor.

The final rollback trace showed all relevant power, GPIO, gate and
clock readbacks identical:

    initial/final CAMA 0001/00a0, CAMD 0001/003c (both off)
    initial/final APB 01288240, MCLK 00000000, enable 00800000
    GPIO52 data/mask/dir/IE before 10,0,0,0 after 10,0,0,0
    I2C CTRL before 07000062 after 07000060
    I2C DIV0/DIV1 before 00400040/0 after 00400040/0
    I2C BUF before 0 after 20

The conservative initial validation returned error -5 because it
compared the I2C command buffer *state* bit 5, not a configuration
bit. The control register difference is the read-only ACK bit.
No persistent I2C mode or rail remained changed. SC6531E specification
6.5.5.2.7 describes the state machine in BUF[7:5], and mode/execute/endian
in BUF[2:0]; the diagram marks the state and pointers read-only even
though the detailed table labels them R/W. The updated validation restores
only configuration bits, checks idle separately, and the host regression
now models the observed volatile state change. The corrected validator
has not needed another physical USB cycle for sensor identity.

Frame capture and sensor initialization are still separate, unverified
tasks. The stock GC6153 descriptor specifies a nominal 240x320 mode;
this is not proof of a captured frame or JPEG resolution.

## GC6153 first-frame diagnostic

`pios-usb probe --capture-camera` is a separate **RAM-only** VITA V2
mode. It is not a `/dev/video0` implementation and does not write
photos to the handset. Point the camera at a well-lit non-sensitive
object before connecting the powered-off phone with key 1.

This mode checks the confirmed GC6153 ID again, then switches the
sensor master clock from 12 MHz (identity) to 24 MHz (mode 0, USER
`0x082a9fa2..0x082a9ffc`). `tools/vita_camera_profile.py` extracts
only the 132 mode-0 register/value pairs from the two verified stock
reads (`0x9afec`, SHA-256 checked); the generated `camera.inc` stays
in ignored `build-probe-v2/`, never in the normal kernel or repository.
Every I2C transaction has bounded retries; a missing acknowledgement
aborts initialization. No arbitrary writes or general scan.

The capture uses the stock interface selection 7 from the GC6153
descriptor at `0x042bb244` and the output dimensions 240 × 320. The
VITA firmware's capture configuration calls USER `0x0800524e` and
`0x08005394`, with ARM handlers `0x04010aec` (interface 7, then stock component order 2: `0x701`),
`0x04010e54` (2 bytes/pixel line length), `0x04010e84` (crop),
`0x0401119c` and `0x04011218` (dimensions), `0x040105c8` (two
DMA planes) and `0x040106ac` (copy pulse and start). The pad route
setup is bounded to the three stock SPI pads (`0x15c`, `0x170`,
`0x164`) and camera selector at AHB `0x160`; `0x0400fe7c..0x0400ffdc`
implements those mux branches. Route 2 leaves MTMS unchanged; this
specific hardware route still requires physical capture validation.
No GPIO53, CCIRRST or flash pad changes. If the camera/JPEG AHB gate,
reset or interrupt line is already owned, or expected pads differ,
the probe refuses to start.

Two aligned pSRAM DMA planes, each with spare capacity and separate
64-byte fences, are prepared before the start. Cache maintenance uses
the SDK range clean/invalidate and write-buffer drain. Capture waits
at most 5000 ms for the single-frame completion flag (bit 4, stock
callback `0x04010064`), aborts on error flags, disables capture/interrupts,
resets its owned inactive DCAM block and restores the gate/mux/clock
configuration before reading RAM. The sensor power is then restored by
the identification path. Inspect the reported status, changed rows,
min/max, fences and rollback; a completion bit alone is not a valid
image. The host accepts only complete changed rows in both planes,
valid fences, successful sensor/DCAM restoration and matching 153,600
bytes and FNV-1a checksum. The file transfer uses ordered 256-byte
chunks through USB stdout (`LIBC_SDIO=0` enforced), suppressed in host
logs; output stays in a private ignored capture directory on Arch. A PGM of the luma plane is emitted
without prematurely assuming color-plane byte order.

`make check-media` tests the synthetic controller and DMA model for full
capture, timeout, fence overwrite, incomplete frame, error interrupt,
sensor write failure, wrong ID, occupied DCAM and mismatched pad plus
host file length/checksum/privacy permissions. `make usb-probe-v2` and
`tools/check_ram.py` verify the ARM probe image. These tests are not
proof of sensor output; only a physical captured frame can establish it.

### First physical DCAM frame (2026-12-31)

The initial RAM capture successfully reidentified GC6153 and wrote all
132 register pairs with acknowledgement. DCAM reported completion after
215 ms, external interrupt 38, status `0x1f`, dimensions `0x014000f0`,
mode `0x601`, crop `0x013f01df`. Both Y and UV planes had 320/320 rows
changed, ranges 64–184 and 6–254 respectively; no spare-plane/fence
corruption and no restoration discrepancy. The sensor GPIO, rails,
APB and clock snapshots matched their initial values; the I2C status
only changed as expected. This is a physically acquired complete DMA
frame (FNV-1a `43f42907`), not an emulator result. The initial USB
host-file transfer was rejected by the server's `fopen` path, so that
first frame was not retrieved. Ordered console chunks replace that path.

### Verified USB retrieval

The second physical run also completed in 215 ms with DCAM status
`0x1f` and no rollback/guard discrepancies. USB received all 600
chunks, verified 153,600 B and FNV-1a `f68eb915`, then saved the
owner-only frame (SHA-256
`e8b126fc20dd9c15cccf4a1c6d16a39e2503a2d8db3f276e1ee601cd2876047e`).
The two planes each contained 320 changed rows. The first plane had
only five values (125–129, mean 126.97, standard deviation 0.53),
the second was constant 6. This is not a visually validated scene.
Exposure/lighting and the input YUV component order need verification
before declaring a usable camera driver. No frame contents are put in
Git; only the integrity and technical capture results are retained.

### Exact GC6153 YUV input order and warm-up

The low-contrast second frame revealed a likely swapped Y/chroma pair;
that inference prompted a direct trace of the VITA stock configuration,
not a guessed swap of the preview pixels:

- GC6153 descriptor `0x042bb244`: `+0x38 = 2` (component order),
  `+0x54 = 6` (skip). USER `0x082aa18c` exports these via `info+0xc`
  and `info+0x14c`.
- `0x08030e70` writes those into the capture config at `+4` and `+0x14`.
  `0x08007816` copies them into DCAM context bytes `+7` and `+0x14`.
- `0x080052f4..0x080052fe` dispatches command 4, and
  `0x080052a2..0x080052ac` dispatches command 5 (normal capture mode).
  The ARM command handlers at `0x04010da0` and `0x04010dd4` program
  DCAM +0x100 bits 8:7 and +0x104 bits 3:0 respectively.
- Executed those stock ARM handlers in isolated Unicorn MMIO memory,
  with commands 0=7, 4=2, 5=6, 6=0 and 7. Confirmed +0x100 = 0x701,
  +0x104 = 0x00400006. The initial diagnostic used order 0 and two
  discarded startup frames; these values were correct neither for
  the GC6153 order nor for its stock warm-up. The corrected diagnostic
  now checks the two exact register readbacks before DMA start.

A bright textured target (e.g. text on paper) is required to assess
scene detail. The PGM remains a luma-only preview. No usable image or
validated color ordering is claimed until the next physical capture.

A physical test of the new order confirmed mode `0x701` and the sensor
write count, but the stricter combined `+0x104` readback guard returned
-23 before starting DMA. The exact rejected field was not logged, so
we do not assume which bit is transient. The new probe performs the
same two-stage skip then bit-22 write as the stock ARM handlers, logs
`+0x104` at start, and checks DMA geometry/addresses and interface
strictly. If skip/decimation readback differs, it allows an additional
500 ms sensor settle (roughly six or more frames at the earlier
~70 ms cadence). An otherwise complete first capture with luma range
under eight gets one further capture after a 500 ms settled-sensor
interval in the same RAM session. It logs the first range and never
claims a flat image is usable. The synthetic regression includes a
self-clearing pulsed bit and a flat first frame followed by a richer
second frame.

### Illuminated physical frame

A dark-pointed run gave uniform luma 33 and chroma 125–130; the
owner confirmed the sensor had been aimed into darkness. Repeating
the *same* corrected probe while illuminated recovered 213 distinct
luma levels, range 6–254 (mean 107.83, SD 76.11); chroma range
67–173, 102 distinct values. Each plane had 320 distinct changed
rows. The 615 ms capture with six discarded frames completed at IRQ
38, status 0x1f, mode 0x701, sampling 6, 132/132 sensor writes,
guard and restoration 0. The USB transfer verified 153,600 bytes,
FNV-1a 6989fd2a and SHA-256
`6bf753a3fd0b151af27532fe5d174a3f39bf996d2a17b146172254e03b8cab05`.
Luma spatial differences and entropy (7.23 bits) establish nonuniform
physical image data. No personal scene contents are included here;
color orientation and actual interactive preview still require the
native app's physical test.

## Resident camera device (ABI version 1)

`include/pios/video.h` is the user ABI. `/dev/video0` is exclusive,
read only, close-on-exec, not duplicable or inherited. Only the local
physical VT and its controlling foreground graphical or terminal
process can capture; SSH sessions cannot. Open reserves a descriptor
without powering the sensor. VIDEOIO_CAPTURE starts acquisition;
VIDEOIO_GET returns geometry, state, sequence, elapsed DCAM time,
error and luma range. Nonblocking read returns EAGAIN while preparing,
then 153,600 packed UYVY bytes (U,Y0,V,Y1) with arbitrary short reads;
EOF is zero and VIDEOIO_REWIND rewinds the same complete frame.
VIDEOIO_STOP or close restores the board and clears frame memory.
Lock, VT switch, backgrounding, process exit and loss of input focus
revoke a live capture. The next session must reopen explicitly; the
driver never exposes a frame after revocation.

Initial acquisition advances the verified sensor initialization and
DCAM capture through scheduler steps, using timed power transitions,
at most one I2C transaction per step, six discarded startup frames,
and only bounded local MMIO waits. An already-powered sensor may
serve another single shot without repeating its initialization (skip
zero); its physical cadence needs verification. A paused preview
powers the sensor down after 2.5 seconds but retains the complete
frame until read/stop. The 76 contiguous 4 KiB camera DMA pages are
allocated and pinned dynamically, below 0x14300000, with at least
16 pages reserved for other kernel operations; the request fails
cleanly if memory is fragmented. This includes two oversize planes
and three fences; UYVY packing needs no extra frame buffer.
If stopping DMA cannot be verified, its pages are quarantined and
future capture refused until reboot.

The mode table is generated locally from the same two verified
factory reads as the USB diagnostic, never added to Git. Ordinary
stock-less emulator builds expose a noncapturing ENODEV stub rather
than fabricated camera images. Model tests cover split byte reads,
EOF, reserve/fragmentation, owner/wipe, clock wrap, cancellation in
power/settling/DMA phases, repeated shots and restoration. The
resident API and app have not yet been physically validated; no NOR
was written to reach this stage.

### Full-screen preview and resident capture cost

The 160x128 physical screenshot of the initial app exposed a portrait
preview only 63x84 pixels, centered with large borders, and a sideways
scene at the configured 90-degree display rotation. Analysis of the
earlier physical raw frame confirms its row pitch: mean absolute luma
difference at lag 240 is 8.381, compared with 81.493 at lag 320.
The source remains 240x320; the logical view must rotate and crop rather
than change DMA pitch. The app uses inverse output rotation, a center
crop that preserves aspect ratio and a compact overlay. The full
resolution still goes to BMP on an explicit shutter action.

VIDEOIO_PREVIEW extends the version-1 device ABI with a 20-byte request
for a native 160x128 or 128x160 RGB565 surface (40,960 bytes). A validated
writable user mapping receives the scaled/rotated READY frame directly
from the two immutable DMA planes. This does not consume the full-frame
read cursor or disturb the sequence. The app can still read the complete
UYVY frame to save a picture; old drivers fall back to streaming preview.
The app no longer delays 300 ms after each displayed frame and requests
the next shot as soon as the prior preview is submitted and a queued
shutter has been handled. No continuous DMA
mode or unverified frame address switching is used.

The capture model still seeds the entire oversize DMA buffer and checks
each spare-plane word and fence. The sentinel is a nonuniform four-byte
word, replacing a bytewise generated marker. The resident path checks
both full changed-row counts and exact luma range; the USB diagnostic
retains the full extrema and FNV hash. An ARM926 instruction-count fixture
with synthetic complete Y/UV planes measured the old seed/inspection
8,018,015 instructions against 1,438,487 for the new resident path
(82.1% fewer). This is a compute-only comparison, not a physical FPS
estimate; sensor cadence, cache maintenance, LCD and scheduler still
matter. VIDEOIO_STATS reports first-frame and latest inter-frame,
prepare, DCAM, finish, and preview times, and the kernel records only
these numeric metrics on stop. The ARM and host fixtures cover both
native display geometries and all four rotation/crop combinations.

### Physical interactive preview and bounded warm recovery

On the physical VITA, the full-screen app captured runs of 14, 13, 2,
4, 8 and 31 frames. Reported warm-frame intervals were 199–202 ms
(approximately 5 captures/s); the first acquisition took 1.8–2.2 s.
Typical board/DCAM setup was 10–11 ms, DMA completion 118–124 ms and
finalization 12 ms. These are acquisition intervals, not measured
panel scanout. The owner's screenshot confirmed horizontal scene
orientation and the full-screen crop with bottom controls. Another
screenshot showed the app's generic camera-unavailable state between
runs. The specific error was not logged in that build, so the cause
is not established.

The next candidate adds detailed frame failure logs (reason, phase,
status, IRQ, sampling, changed rows, guards, restoration and elapsed),
and records numeric preview timing in a shorter non-truncated line.
A warm request may make one further single shot with one discarded
startup frame after a short delay, but only for timeout, IRQ error or
incomplete rows and only when sensor ownership, full DCAM restoration
and guard integrity are confirmed. A geometry/configuration mismatch,
guard overwrite or failed hardware restoration does not retry; a guard
overwrite also disables later sessions until reboot. An unsuccessful
retry still reports error rather than showing a partial frame. This
policy and an injected warm IRQ error/recovery sequence pass the
synthetic model. Physical validation of the new retry candidate is
pending; the diagnostic timeout remains five seconds, while the
resident classifier uses bounded 2.5 s initial / 1.2 s warm DMA waits.

### Second physical test and stock error handling

The first warm-recovery candidate (`e670389`) was physically tested
after RAM boot. Sessions delivered 47, 27 and 80 complete frames, with
two, one and two recovered faults respectively. All observed failures
were `rc=-25`, stage 22, raw DCAM status `0x47`, IRQ `0x40`, on
warm skip 0 and sometimes the skip-1 retry. Guards and both DCAM/sensor
restorations were consistently zero; the failure happened before the
completion bit, in 27–104 ms. The reported RGB565 conversion took 21 ms,
DCAM 112–122 ms, preparation 10–11 ms and finalization 12 ms.
This establishes the failing hardware status, not a corrupted
user framebuffer or a DMA overwrite.

The VITA's own stock IMAG ARM IRQ path at `0x04015570` tests raw
status against `0x460`, including bit 6. Its table at `0x04033cd8`
maps index 6 to `0x0401173c`; the handler calls the actual capture
stop routine at `0x04010890`, then invokes its registered callback.
USER registration at `0x080054d6` selects callback index 6 and
`0x080051bc` sends event 5 while limiting its error counter to three.
This proves it is a real error, not a completion notification that
may safely be ignored. It does not establish the register vendor's
symbolic name or the exact electrical cause.

The stock mode selector at `0x0401098c` differs between mode 1 and
mode 2: mode 1 clears bits 1/2 in controller control, mode 2 clears
bit 1 and sets bit 2. The mode-1 DONE callback clears the run bit;
the mode-2 CAP_SOF handler at `0x0401165c` advances an address
list and updates the two DMA addresses. The original PiOS probe
used mode 2 successfully for its isolated single frame, but the
resident implementation repeatedly reset it instead of being a
continuous DMA address-list producer. The next resident candidate
uses stock mode 1 for its bounded single shots. The previously
validated synchronous USB diagnostic retains its original mode 2.

Recovery keeps the sensor powered on the first transient retry and
uses one discarded frame. After a consecutive transient error,
the next retry first performs a verified full sensor power-down
then the six-frame cold warm-up; recovery is limited to three
attempts and an eight-second request deadline, and never proceeds
on guard/configuration/restore failure. Synthetic tests confirm
the distinct mode control bits, complete/error recovery and
strict fences. Hardware validation of this candidate is pending;
it does not claim that changing mode alone solves the electrical
error.

### Third physical test and revised framing

The isolated RAM boot of `79cfe95` (mode 1) failed on its first cold
frame: stage 22, rc -25, raw 0x4f, interrupt 0x40, skip 6, elapsed
638 ms, both hardware restorations and all spare/guard checks zero.
No image was published. Mode 1 did not solve the sensor/controller
error; revert to the previously proven mode 2 control (0x24).
The local SC6531E device specification gives feature and pad details,
but its available text has no DCAM error register definition.
Therefore do not assign a vendor symbolic name to bit 6 yet.

The new candidate discards one frame at every warm DCAM restart
rather than immediately capturing at an arbitrary sensor phase. This
may lower throughput compared to skip 0; it is an explicit stability
experiment. Cold capture failure can also retry only after a verified
complete power-down; total attempt count and wall deadline remain
bounded. An additional read of the controller's observed input size
register (+0x13c, read by the stock handler) is logged before reset
to distinguish framing from DMA issues. No new register writes or
foreign address ranges are introduced. The model verifies the snapshot
survives reset and all previous restoration checks. Physical
validation of this revised mode-2 policy is pending.

### Fourth physical test of mode-2 recovery

RAM boot of `58da1de` was confirmed on 2026-12-31. The local Camera
1.1.0 session produced 149 complete frames and stayed open until the
owner exited after approximately 32 seconds. It recovered six frame
requests from eight genuine DCAM bit-6 errors (two requests required
a second retry with full sensor restart). Every logged fault had
zero guard or restoration errors, stage 22 rc -25, raw 0x47 and
interrupt 0x40. The observed input-size register remained zero on
these faults, so it did not identify an actual wrong geometry.
No unrecoverable error occurred in that session. The final timing
counters were: first frame 1913 ms, last inter-frame gap 209 ms,
DCAM 130 ms, preparation 10 ms, finalization 12 ms, RGB565 preview
21 ms. This confirms bounded recovery on hardware; it is not proof
that the underlying framing error has disappeared, nor that every
future session will be uninterrupted. The steady preview remains
approximately five frames per second.

### Bounded warm retry candidate

For a warm request with a verified rollback, stage 22, rc -25 and raw
0x47 on the second failure, retry once more without cycling the sensor.
Reserve the third retry for cold reinitialization. Keep all existing
frame, DMA, ownership and deadline checks. This targets the two long
stalls above. It does not diagnose bit 6 or establish a higher FPS.
Host coverage is in tests/video_memory.c. Physical timing is pending.

### Visible preview and warm capture

In two USB sessions with the graphical Terminal still focused, the
driver reported 144 frames (27 recovered requests) and 283 frames
(7 recovered requests). Those counts were captures, not presentations.
A separate focused display sample advanced by 76 frames in 15.15 s.

The next candidate requires the graphical client's own input focus,
converts quarter-turn RGB565 previews in eight-row strips, and uses
skip 0 on the first warm attempt. Warm retries still discard one frame
and cold initialization discards six. Keep tracking bit 6 and compare
visible frame counters under equivalent network loads. Host tests verify
pixel equality for both panel dimensions and all rotations.

### Warm skip 0 regression on the physical VITA

USB RAM boot of 052b8d1 reached the camera from the graphical Terminal
with the focus change. After seven completed frames, raw 0x47 occurred
at 73925 ms (skip 0), then twice with skip 1 and once with skip 6 after a
sensor restart. The bounded recovery budget was exhausted. One failure
sequence cannot identify the underlying cause. Restore the previous
warm skip 1 on every request and keep strip conversion (last RGB time
14 ms). Compare visible display counters again on hardware.

### Warm skip 1 with foreground activation and strip conversion

RAM image 6228b4ccb09cc4c83c63c83526fd5628f054fb6fe562b5508c374fd9d25e9156
booted from USB with /dev/video0 present. Launching Camera 1.1.0 from
Desktop 3.4.4 Terminal produced a visible preview confirmed by the
operator. Physical display counters went from 96 to 195 in 20.132 s
(4.92 presentations/s). The camera closed after 284 completed frames.
Fourteen requests recovered from 17 bit-6 events, including one third
retry. Closing metrics: first frame 1789 ms, last gap 200 ms, prepare
11 ms, DMA 126 ms, finish 12 ms and RGB conversion 14 ms. No change in
overall frame rate is established. Bit 6 remains unresolved.

### Status bit timing on the physical VITA

RAM image 772d5d99c68d0e2b50e0ad224dc711c709d106c29cc51ffd516fbb05510d96f4
(7da55fd) logs when each raw status bit is first polled. One session
captured 187 frames, and five requests each recovered on the first retry.

| ms after start | bit 1 | bits 0 and 2 | bits 3 and 4 | bit 6 |
| --- | --- | --- | --- | --- |
| Good warm frames (3) | 27-29 | 64-65 | 126-130 | none |
| Failed frames (5) | 27-29 | 61-65 | none | 80-114 |

Every failure came after bits 0 and 2, partway through the kept frame and
not in the discarded one. The longest gap between polls was 6 ms in both
groups, so slow polling is not indicated. Errors were logged at 127111,
131991, 136876, 141785 and 152105 ms: gaps of 4880, 4885, 4909 and 10320.
The previous session has some gaps near 5 s but also irregular bursts.
No PiOS timer has been matched to this spacing. The cause is unresolved;
a run with Bluetooth stopped is the next comparison.

### Bluetooth comparison on the same boot

| Run | Uptime | Bluetooth | Frames | Recovered errors | DMA start to end | Longest poll gap |
| --- | --- | --- | --- | --- | --- | --- |
| 1 | 122-163 s | on | 187 | 5 | 126-130 ms | 6 ms |
| 2 | 324-356 s | off | 152 | 0 | 144 ms | 1 ms |
| 3 | 434-461 s | on | 127 | 0 | 140-141 ms | 1 ms |

The last two columns are from the first good warm frames of each run.
Run 3 was clean with Bluetooth connected, so this does not show that
Bluetooth causes bit 6. USB stayed connected in all three runs, so the
cable does not separate them either. Run 1 started each capture at a
different point relative to the sensor and had longer poll gaps; whether
that is a cause or a side effect is unknown. Runs 2 and 3 held a 200 ms
cadence (5 captures/s). Bits 2 and 3 are 63-65 ms apart, so each cycle
appears to span three sensor frames. That is an inference from timing.
