# VITA IV PAN validation notes

This is a record of individual trials, not a claim about the current
build or a fix for HCI `0x08`. See the [PAN guide](pan.md) for commands
and the [CM4 integration notes](experiments/cm4-atlas/net-live/README.md)
for the later physical build and the separate DHCP takeover regression.
The historical Breakout diagnostic variant is no longer a build target.

## Display transport comparison on VITA IV

- Prior isolated IRQ22 A/B with Breakout Auto: full LCDC reported HCI
  reason 0x08, then PAN recovered in 14.442 s. Changed-span PIO ran
  180.012 s without an observed drop. A single pair does not establish
  causation. The PIO run included additional SSH queries.
- Test image c552a859 adds volatile display mode selection and counters.
  See [display validation](display.md). The HUD packet and ownership API did
  not change. The ARM register tests cover cropped DMA offsets, odd
  overlay widths, retiring transfers, IRQ22 and timeout recovery.
  Unicorn cannot establish on-panel blending, radio stability or FPS.
- The SC6531E manual table 5-12 lists LCDC and DMA as distinct bus masters.
  General DMA channel priority has not been changed. Physical trials
  should record display stats, procs, bt stats and dmesg on both sides
  of each run. Only one application may own fb0. Benchmark each game
  with a concurrent HTTP download and check that the PID survives.
- Physical results for c552a859 are in Documentation/display.md. Full
  PIO ran 180.009 s. LCDC partial completed two Torus downloads. The
  OSD trial timed out and switched to PIO before HCI 0x08. PAN returned
  in 21.613 s. The temporary Breakout ELF was removed. The word-aligned
  OSD revision 2c255612 passed the ARM LCDC test and physical panel
  verification. Torus with HUD completed six transfers. Breakout with HUD
  still saw two HCI 0x08 events. See [display validation](display.md). The NAP
  retry change after a page timeout was tested separately in Unicorn,
  not included in that physical image.
- Breakout without HUD on 2c255612 stalled with ACL still connected.
  Manual disconnect on Arch restored PAN in 13.356 s. The temporary
  test ELF was removed. See [PAN diagnostics](pan.md#sc6531e-mailbox-interrupts) for the TX stall
  watchdog. Host tests cover queue progress, reset and timer wrap.
  Physical recovery with the watchdog remains unverified.

## Physical IRQ29/30 test, 2026-12-20

RAM image ab0ad01e6a12929c24651c6ce660594df3be5e26f773b8c94dec50c9a455f3ba,
Arch NAP, local 1 MiB HTTP object, OSD driver. At the first lease the
VITA recorded 92 RX and 42 TX interrupt observations. Idle downloads
measured 159.6, 171.2 and 160.0 KiB/s. The test used the same uncapped
Breakout Auto ELF (SHA-256 prefix 1c8991ba), read back over SFTP.

| HUD | Completed KiB/s | Fourth transfer | fb0 to HCI 0x08 | Queue fast+bulk at stall | PAN recovery |
| --- | --- | --- | --- | --- | --- |
| On | 44.9, 48.1, 40.0 | 35% | 100.098 s | 5+2 | 27.068 s |
| Off | 56.3, 58.9, 58.1 | 16% | 77.512 s | 2+2 | 36.438 s |

Both two-second stall samples had busy=0, acl=5, free=0 and rx=0.
The last post and IRQ30 were observed in the same millisecond. No
further IRQ30 or completed-packets event was observed before disconnect.
There were zero stray TX interrupts and no late completion in the last
service window. BTPA read 0 and LED 0x10 at both stalls and disconnects.
A timeout-based release of the TX mailbox is unnecessary to reproduce
these failures. The underlying cause of the radio silence remains open.

The last recorded RX IRQ before each stall and the RX IRQ delivering
disconnect were separated by 5120 and 5119 ms (sys_now). Use differences
within one clock domain. The kernel log prefix uses scheduler uptime.
On Arch, btmon handles 6 and 7 independently recorded reason 0x08,
21.522 and 21.041 seconds after their last inbound ACL data. These
intervals do not establish negotiated supervision settings. Handle 5
belongs to the previous image. The first test harness issued extra
status queries during the second trial. Avoid attributing a rate
difference to the HUD alone. Local logs are build/display-ab/irq30-drop
and irq30-drop2, with client output under build/pan-perf/irq30-*.

Torus with HUD stayed open for 73.641 s (PID 90) and completed three
downloads at 58.5, 59.9 and 58.3 KiB/s. IRQ30 rose from 3548 to 4208
with no change in late, TX full or TCP drop counts. Display timeouts
remained zero. This sample does not establish sustained stability.

## VITA IV physical radio trial, 2026-12-20

RAM image 20208a73, diagnostic ELF 877440a4, Arch NAP (hci1), LCDC,
no HUD. The local HTTP origin was the Arch machine itself. This measures
PAN and TCP, excluding WAN throughput. Each completed file was 1 MiB.
Read Link Supervision Timeout returned 8192 slots on the VITA (5120 ms)
and 32000 on Arch (20000 ms). The readings are local to each controller.

The original host path at 0xb78 sets bits 5, 12 and 20 at AHB +0xc4
and bits 28 and 29 at +0xb4. Replaying through 0xb94 in Unicorn
confirmed those OR operations for three seed values. The bit meanings
remain undocumented; these masks do not establish a bus policy.

The live SMC words at +50/+54/+58/+5c were 0x0acc1fff, 0x0053ffff,
0 and 0x16000000. AHB +b4 and +c4 both read 0x08080808. Neither
stock OR mask was present. This compares live PiOS reads with a stock
code path replayed in Unicorn. Execution of that branch on the physical
stock handset and register readback semantics remain unverified.
Clock +4c/+2c/+30 returned 3, 2, 0x100, consistent with the compared
selectors. APB +a8 was 0x21698261, PA 0 and LED 0x10. These snapshots
cannot measure PLL jitter or power transients. No tuning writes were made.

On solid, fb0 opened at 134256 ms. TX stalled at 184627 ms (all five
ACL credits outstanding). At 186183 ms the controller still returned
RSSI -59, quality 255, failed 0. Disconnect 0x08 followed at 187747 ms.
In the separate BT clock domain, event RX minus last Number Of Completed
Packets was 193306 - 188186 = 5120 ms. A command completion during that
interval demonstrates host/controller communication despite stalled ACL.
A failed-contact reading of zero does not establish a healthy RF path.
DHCP returned at 201117 ms.

| Arch test order | Completed KiB/s | Interruption |
| --- | --- | --- |
| Idle | 174.8, 176.5, 180.0 | none |
| RAM setup | no transfer | SSH process query returned 255, excluded |
| Solid | 52.7 | second file at 95%, HCI 0x08 |
| Checker | 50.9, 52.1, 50.6 | none in 90.197 s |
| Auto | 23.0 | second file at 49%, HCI 0x08 |
| RAM repeat | none | first file at 50%, HCI 0x08 |
| Idle repeat | 175.9 | none |

Progress is the last line received over SSH, not bytes acknowledged.
Auto had RX minus last completed-packets event of 7746 ms and RAM
5122 ms. HCI RSSI/quality/contact replies continued during stalls
including 185 ms before the RAM disconnect. Controller command handling
and ACL delivery can diverge. The stock timeout interval cannot be
inferred from the last host TX completion alone.

RAM ran the same ELF and held fb0 without writing game frames.
The LCDC frame counter still includes console redraws outside the
game lifetime (74 increments across the wider RAM test window).
Continuous game scanout is therefore not required for a timeout.
Arch RSSI varied from 0 at baseline to around -14 on Auto and RAM,
then -12 on the idle repeat. These sequential trials do not isolate
RF conditions, memory traffic or CPU load. No display timeout was
reported in these samples.

A second Auto trial used a supervisor launched via SSH with child output
redirected to the card. It completed 1 MiB at 28.3 KiB/s, then reported
TCP -13 after 137240 bytes of file two. The controller logged 0x08 at
621838 ms, 50.175 s after fb0 open. Its mailbox gap was 6 ms. This run
confirms the failure without depending on delivery of progress over SSH.

## Cross-peer measurements, 2026-12-20

Image 677546b9, same 1 MiB HTTP file, LCDC, no HUD, no FPS cap.
The Android path included Wi-Fi from the Arch server to the Redmi.
These are individual trials, not estimates of peak performance.

| Arch PAN workload | KiB/s | User dispatch / LCD task elapsed ms |
| --- | ---: | ---: |
| Idle | 175.5 | 507 / 24 |
| Breakout RAM | 25.8 | 30722 / 18 |
| Breakout Auto | incomplete, 0x08 | unavailable |
| Increment loop, 1 KiB | 145.0 | 4908 / 35 |
| Increment loop, 128 KiB | 150.7 | 4815 / 32 |

The two increment loops used 4096 volatile word increments per yield.
Counters bracket each transfer and include scheduling and syscall
overhead. They do not count physical pSRAM cycles or CM4 execution.
Auto lost the link 15784 ms after fb0 opened. IRQ30 late count was
unchanged during the stall, and the CM4 answered a radio query with
all five ACL credits outstanding. AHB +b4/+c4 again read 0x08080808.
The original boot fragment ORs 0x30000000 and 0x00101020 respectively.
No register writes were attempted. The field semantics remain unknown.

On Redmi PAN, the VITA received a PAN lease and the Arch HTTP server
saw the Redmi Wi-Fi source address. The first idle transfer reached
26.8 KiB/s. The first Auto transfer timed out, with the devices moved
closer near its end. At approximately 10 cm idle reached 50.9 KiB/s
and Auto again ended in ETIMEDOUT. Both Auto trials stopped on the
first failed file. Neither showed HCI 0x08 in its logged window. The
same Android ACL persisted. The Android power policy logged requests
for sniff mode. These do not establish the negotiated mode. The next
ARM build logs HCI Mode Change status, handle, mode and interval in
slots. Only status zero confirms the reported mode. Tested with injected
events, not yet on hardware. No supervision or FPS limits were changed.

## Emulated coverage and limits

- The PAN IRQ test injects IRQ29/30, concurrent pending interrupts,
  FIFO pressure and delayed completion. Unicorn cannot establish
  physical routing, timing or RF stability.
- Native and ARM radio tests cover error status, signed RSSI, contact
  counter width, register selection and injected HCI Mode Change events.
- Saved-bond tests use synthetic keys on disposable FAT. They cover
  legacy migration, recovery, two-peer switch, reboot and scoped forget.
  Switching peers was verified on the VITA in image 677546b9; physical
  persistence across reboot was not established by that trial.

## 2026-12-22 — stock AHB +0xb4 bits on master

RAM boot on the VITA IV, master a4fc3b6 plus the +0xb4 change, image
`63a7676b012cf5224b064019e32b94e05608c35107e279f4e5a1856c8c710aea`.
After board validation and before sys_start, the PAN image ORs 0x30000000
into 0x205000b4, matching the operation at stock 0xb78. The individual
bit functions are unknown. Unlike the isolated AHB experiment, this run
kept master's existing APB29 behavior. `bt hwregs` before and after load
reported AHB +b4 0x38080808, +c4 0x08080808 and APB +a8 0x21698261.
The Unicorn MMIO test checks the write and preservation of other bits,
not Bluetooth behavior.

Four OpenSSH PTYs ran foreground `hud on`, `top`, `DISPLAY=:0 breakout
--auto`, and an idle shell. In PIO mode after a 30 s wait, a fifth
connection fetched all eight PNGs in /sd/pictures/screenshot (510360
bytes per batch). An initial batch passed PNG CRC checks but the harness
lost the static top header from its rolling buffer. The repeat checked
ongoing output instead, with three consecutive SFTP batches taking
21.39, 21.46 and 21.80 seconds including login. All 24 PNGs passed
chunk CRC checks. The fourth PTY listed all three foreground processes
after the transfers. The four PTYs stayed connected until cleanup.

One BNEP generation throughout, CM4 lease 1, fallback 0, RPC loss 0,
timeout 0, delayed 1, peak 217 ms. Host TX full 63, errors 0, TCP drops
0, late IRQ30 227. No HCI disconnect observed. These are repeated
transfers on one boot, not proof of the cause of earlier 0x08 events.
