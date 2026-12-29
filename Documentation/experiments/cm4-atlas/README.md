# CM4 Atlas — SC6531E, Bluetooth 17.47.4

Offline inventory for the VITA IV. The [physical counter](../cm4-net/README.md#physical-counter-trial--2026-12-21)
established that the pre-sleep callback can run on the board. **All counts
below are from the unpatched controller in Unicorn**, not that counter.
No board loader, peripheral writes on hardware or firmware redistribution.

```sh
make -C lab/cm4-atlas check ROM=/absolute/path/to/cm4-rom-28a549e6.bin
```

Use the same local IRAM and pSRAM inputs and build tools as cm4-net.
The replay checks all three hashes, runs reset to WFI, then requests HCI
version, buffer size and version. The harness invokes IRQ9 three times
and IRQ8 twice (no final ACK). The original 17.47.4 string, exact replies,
return to sleep, ROM stubs and two tail references are checked. The model
supplies completion bits, uses memory for MMIO, does not load the board's
configuration overlay, and emulates neither RF nor DMA nor NVIC scheduling.
It does not populate all the banks listed by the manual.

## Address space and evidence

[Standalone hardware test](physical.md#independent-iram-storage--vita-iv-2026-12-21):
0000–7fff passed two full write/read passes; 8000–9fff failed every
comparison. Cache labels below are manual hypotheses, not ownership.

[regions.csv](regions.csv) uses half-open ranges for the IRAM-at-zero boot
selection. These 42 records are landmarks, not distinct physical allocations.
Unlisted addresses are unknown here. Sources: SC6531E/M device specification
§7.1.5.1–3 and table 7-2 (`manual`), Cortex-M private peripheral bus (`ARM`),
drivers/bluetooth/{bluetooth,mailbox}.h (`driver`), reset SP (`reset`),
and candidate boundaries from firmware literals and boot stores (`literal`,
`boot`). The manual describes switched banks: ARM9 ownership, IQ capture
and cache mode affect access. The 1 KiB dual-port store is not the entire
AHB decode window. Do not combine copies of the same data in different
address views or assume Unicorn aliases the two shared windows.

```text
CM4 view (selected addresses, exclusive ends)
00000000 ---- 37d4 ---- 47d8 ---- 5800 ---- 8000 ---- a000
  IRAM image    cleared   upper     cache     switched
                to SP               banks     banks
10000000 ---- 100326c8 ---- 10036fac ---- 10037000 ---- 1003c000
  image         18,660 B      84 B          20,480 B
1f000000 ---- 1f008000  ROM
301003f8 ---- 30100400 ---- 301005f4 ---- 301007e8
  H4 sizes      commands      events
50000000 ---- 50000400  shared SRAM (ready +320, version +322)
50300000 .... 50600000  similar access patterns, not proven aliases
52000000 .... 52ffffff  peripheral window, including BT_TOP at 52500000
```

## IRQ dispatch

[Observed vectors](baseline/vectors.csv). Entry PCs are even, function
pointers include the Thumb bit. All 32 external IRQ stubs encode their
own channel ID. Static decoding and the two replayed paths agree:

```text
IRAM [0x40 + 4*n] -> ROM veneer -> 1f000002 -> 1f000274
  -> IRAM 000000d4 -> [0x138 + 16*n + 8] -> handler
                                IRQ8  0x1c0 -> 1002c54c  ACK
                                IRQ9  0x1d0 -> 1002c48a  command
```

All 32 handler pointers start zero. Fourteen are populated after boot;
the table did not change across the HCI queries. A populated pointer is
not an enabled interrupt (note channel 3, tied low in the manual). A zero
pointer is not a free IRQ. The ARM9 IRQ numbers are a separate namespace.

## Memory ownership and discrepancies

- Boot writes all 4,100 bytes between the IRAM image and SP. The next
  40 bytes precede a 4,096-byte calibration bank. Neither is available
  for allocation on this evidence. Upper switched banks above the replay mapping cannot be
  assessed by zero counts.
- [Tail evidence](baseline/tail.csv): PC 1000dfc0 stores 10036fac at
  10008674. PC 1000b400 publishes 10037000 at 301003ec, in a structure
  with a 0x1400 field at 301003e0. Its units are unverified. Neither store
  writes through the pointer. No direct tail accesses were seen. Keep the
  entire 39,224-byte tail reserved pending consumer and DMA analysis.
- Reserved 50300000 and documented cache control 50600000 share 33/33
  first-page patterns (phase, offset, width, direction, PC, hits).
  Register values, ordering and hardware equivalence are not tested.
  Both +0x64 flags are synthetic. Reserved 52a00000 has 39 writes and one
  read in boot. Do not turn these observations into hardware probes.
- Next: follow consumers of 10008674 and the 301003d4 descriptor, separate
  board configuration effects, and compare connection/sleep lifecycles
  before allocating any new code or buffers.

## Outputs under build/cm4-atlas

[Baseline](baseline/coverage.csv) counts distinct guest bytes per direction.
R/W/X overlap. X means instruction-hook span, not permissions or function
coverage. The image denominators include data. Host writes and memory reads
by the observer are excluded. Gaps do not imply free space.

| Image | Hooked instruction bytes / image bytes | Fraction |
|---|---:|---:|
| IRAM | 274 / 14,292 | 1.92% |
| pSRAM | 12,478 / 206,536 | 6.04% |
| ROM | 2,064 / 32,768 | 6.30% |

`ranges.csv` coalesces observed byte flags. `sites.csv` records data
accesses by phase and PC outside the IRAM and pSRAM images, retaining
unclassified addresses. `calls.csv` lists 394 BL/BLX sites among 5,774
distinct instruction PCs; register operands are unresolved, tail calls
excluded. `vectors.csv` compares handler slots over time. `tail.csv`
combines aligned input words (possible false positives) with 32-bit guest
stores pointing into the tail. No single percentage describes chip knowledge.

## ARM manual cross-check

**Physical, standalone benchmarks** (both pSRAM and IRAM runs): CPUID
`410fc241` matches DDI 0439C §4.3.2, Cortex-M4 r0p1. After requesting trace
and cycle counting, DEMCR was `01000000` and DWT_CTRL `4f000001`. DDI 0439C
(DWT register summary, reset value footnote) identifies `4f000000` as four
watchpoint-only comparators. DDI 0403E.e C1-737 defines NOCYCCNT (bit 25)
and NOPRFCNT (bit 24): both set. CYCCNTENA readback alone is insufficient.
Use the verified SysTick path in isolated benchmarks. This does not give
the extension ownership of the stock timer or prove debugger access.

**Stock guest replay** ([ordered core writes](baseline/core.csv), values
from memory-backed MMIO, not physical readbacks):

- NVIC_ISER0 at E000E100: requested mask 8fe0170c covers exactly the 14
  populated dispatch slots. This includes source 3 despite the manual's
  tied-low label. No evidence of an external signal on that line.
- At 1000edf6, IPR2 (E000E408) receives 00002000. In little-endian order
  IRQ8/9/10/11 request priorities 00/20/00/00 (DUI 0553A p. 4-7).
  Lower numbers have higher urgency. Preemption depends on implemented
  priority bits and grouping. Unicorn did not arbitrate interrupts.
- In each of four sleep entries, 3780 sets SCR.SLEEPDEEP at E000ED10,
  378c sets bit 6 at 52700200, 379a sets bit 3 at 505000d4, then WFI at
  37a2. On three synthetic resumes, 37b0 and 37b8 clear those SoC bits in
  reverse order. Their electrical functions remain unknown. The sequence
  requests deep sleep; it does not establish actual power gating. DUI 0553A
  "Wakeup from WFI or sleep-on-exit" explains why PRIMASK=1 can permit
  wake before servicing a pending IRQ. Keep extra work outside this path.

**IPC constraint:** DDI 0439C §§3.5–3.6 describes a one-entry write buffer
and local exclusive monitor. DDI 0403E.e "Operation of the global monitor"
distinguishes interprocessor exclusion. Do not assume LDREX/STREX alone
synchronizes an ARM9 writer. Keep single-writer ownership and verify external
cache maintenance separately. The ARM manuals do not specify Spreadtrum's
cache banks or the GLB/AHB fields (SoC manual §7.1.5.4 references two XLS
files).

## SC6531E/M document reconciliation

Page numbers below use printed folios (989-page edition). In the 969-page
copy, printed pages 22–989 correspond to PDF pages 2–969. The absent folios
2–21 do not account for missing CM4 register definitions.

- pp. 98, 103, 105: CM4 0x4800–0x57ff is assigned to BT calibration
  (ARM9 0x40007000–0x40007fff) in the IRAM-at-zero view. Do not allocate.
  pp. 102–105 describe conflicting cache partitions even within the same
  boot selection. The Atlas uses the detailed pp. 750–752 layout as a
  working model, not a verified bank layout. Boot selection 0 is the
  external boot alternative, not a prerequisite for every reset (p. 754).
- pp. 110–111: 0x8b0001a0 bits 21:19 describe ARM/DSP switching, not
  established CM4 ownership bits. pp. 247–248 list all DMA request IDs:
  0 software, 1–4 UART0/1, 5–8 SPI0/1, 9–10 IIS, 11–12 SIM, 13–16 VBC,
  17–21 USB EP0–4, 22 USB EP5, 23–24 MIDI, 25 rotation, 26 GEA,
  27 Fmark_lcm, 28–29 UART2 TX/RX, 30 SDIO_WR, 31 reserved. Request numbers do not establish channel capabilities,
  CM4 reachability, or inter-master priority.
- p. 755: WFI, WFE and sleep-on-exit are all specified. Only WFI was
  observed here. The manual says the ARM9 does not issue SEV.
- pp. 907, 927–928, 944–945: analog global base 0x82001400. Offset 0x6c
  controls BTPA bypass (bit 9), protection power-down (1), and regulator
  power-down (0, active high). Stock guest PC 0x1000dff8 writes zero,
  requesting power on. Physical `bt regs` PA=0 during terminal, Torus and
  Breakout samples agrees, but is neither a voltage measurement nor a
  disconnect-time sample. Offset 0xe0 bit 12 enables BTPA power-down in
  deep sleep. Its live state and the broader power sequence remain unknown.

## Document audit: shared memory, sleep and alternate layouts

**Physical update:** [Eight marker trials](physical.md) ruled out a simple
1 KiB mirror at the four sampled pairs in standalone mode. The calculation
below describes the hypothesis tested, not an observed overlap.

Printed p. 97 marks only `30100000..301003ff` for BT inside the larger
ARM9 window. The CM4 manual likewise specifies 1 KiB at `50000000`.
The firmware and physical PAN driver use *logical* addresses past that
boundary. The emulator maps the host window linearly, not as a 1 KiB
mirror. It cannot resolve the physical decode. For example, the replay
reads `30100400` at PC `1002c4c2` and writes `301005f4` at `1000b496`.

| Host offset (inclusive) | Use | If only low 10 address bits select storage |
|---|---|---|
| 3f8–3ff | H4 sizes | 3f8–3ff |
| 400–5f3 | 500-byte command buffer | 000–1f3 |
| 5f4–7e7 | 500-byte event buffer | 1f4–3e7 |

In that hypothetical model a contiguous controller-to-host batch of N
bytes overlaps offset X starting at N = X - 0x1f4 + 1. Ready (+320)
would overlap at 301 bytes, the lab counter (+324..327) at 305–308,
and the descriptor at +3d4 at 481. The three replay replies were only
14–15 bytes. The physical transfer logs lack correlated slot lengths
and contents. This does not demonstrate aliasing, corruption or a cause
for HCI 0x08. Do not assume the version bytes remain independent during
traffic. A future comparison should observe naturally received long
batches and the corresponding low offsets before ACK, without changing
live payloads or using the suspect counter as the reference.

- pp. 103–105 explicitly show a cost-down alternative: 18 KiB IRAM,
  4 KiB calibration, two 4 KiB data banks at +5800/+6800 and 2 KiB tags
  at +7800. This 32 KiB layout and the 40 KiB layout are alternatives,
  not additive. The chip variant is not established by the CPU revision.
- pp. 107 and 753 label the same row UART1 and Reserved, whereas p. 747
  describes BT logging. Retain the ambiguity. pp. 756–757 assign IRQ27
  to AUX_TIMER, 28 to GPIO, 29–30 tied low, 31 to BT_TIMER3.
- p. 755 wraps "0 mean sleep" across lines; SCR bit 2 agrees with ARM.
  §7.2.6 p. 759 distinguishes the CM4 master sleep permission for chip
  deep sleep, powered but clock-gated CM4 during chip deep sleep, and
  32 kHz-only BT sleep. SCR alone does not establish any of those states.
  The two observed SoC bits are not yet identified as master permission.
- pp. 951–952: LDO_XTL_EN1 at analog base +0xfc (820014fc) has BTPA
  external XTL and XTL buffer controls at bits 3 and 2. These are not
  core frequency controls. No live reading is asserted.

## Cross-edition audit of BT_TOP

Use printed page numbers. The indexed 989-page PDF renders some labels
as empty boxes in Fig. 7.1-2 (p. 749). Inspect **PDF page 729 of the
969-page copy** for the corresponding diagram. Its S3 branch labels
BusMon_REG, AHB_REG, ICACHE_REG, DCACHE_REG and SHARE_MEM separately.
The diagram supports distinct cache control blocks but supplies no
addresses. The dual 503/506 access pattern above is consistent with this
design, not proof of which block is which. Keep 503 reserved in the map.

- §7.1.2 (p. 747) explicitly specifies 1 KiB dual-port shared memory for
  the Cortex-M4 and ARM9. The DSP single-port description does not apply.
  The `1KB/64KB:256X32BE` annotation (p. 97) does not define the decoding
  of higher address bits. Neither 64 KiB of RAM nor wrapping at 64 KiB
  follows from it. ARM peripheral bit-banding does not cover 50000000.
- p. 101 maps ARM9 global control at 8b000000–8b000fff. p. 108 refers to
  an SC6531 ARM9 APB Control Register spreadsheet for ID addresses. That
  reference does not establish its coverage of BT registers. The indexed
  PDF contains no embedded files. Neither edition's extracted text matched
  the full addresses 8b000160, 8b000278, 8b000280, 8b0002a8 or 8b0002b0
  after removing whitespace and underscores and ignoring case. This test
  cannot exclude split base/offset tables or image-only fields. Keep the
  driver and firmware evidence separate from manual definitions.

## Stock ROM cache selection (17.47.4, offline)

The guest reaches `1000b192 -> 100301b0 -> 252e`. The IRAM function
pointer slots hold Thumb addresses. The four calls observed in order:

| Call PC | Slot | Entry PC | Role inferred from access trace |
|---|---|---|---|
| 25a2 | 9ec | 1f000792 | select 50600000 |
| 25a8 | 9e8 | 1f00076c | common setup |
| 25ae | 9f0 | 1f0007ca | select 50300000 |
| 25b4 | 9e8 | 1f00076c | common setup |

Both selectors rewrite the descriptor at IRAM 338. The word at 340
holds base + 20; the pointer at 33c selects the array of eight register
addresses at 3c4 or 3e4 respectively. Each pass has **107 ordered
accesses at 15 distinct offsets**. PC, relative offset, direction and
value all match in this model, a stronger check than aggregate counts.
`build/cm4-atlas/cache.csv` contains both passes. All offsets here are hex.

The ROM polls bit 0 at +64 following a write to +58. At 1f000744 this
is a bounded loop. Our replay supplies that bit at both bases and uses
ordinary memory for the other registers. The apparent command/status
relationship is not a register specification. The terminal writes at
+40 clear then set bit 0. Neither access order nor data identifies I vs D.
The two selectors demonstrate intentional use of 503 despite the manual's
reserved label, not two independent physical banks. No physical cache
control changes are part of this experiment.

## Isolated IRQ sweep

Run `make -C lab/cm4-atlas check-irqs ROM=/absolute/path/to/cm4-rom-28a549e6.bin`.
Unlike the stock HCI replay above, `irqs.py` forces each of the 14 installed
vectors in a separate boot after the unmasked resume point. It checks the
ROM entry, dispatcher slot read, handler PC and a peripheral write. IRQ8
acknowledges an outstanding version reply and clears the busy byte. IRQ9
carries a real H4 version request. Other vectors use idle peripheral state,
without inventing a packet or simulating a radio link.

[Results](baseline/irq-results.csv): 13 returned with balanced stack, reached
WFI and answered a subsequent HCI Read Buffer Size exactly. IRQ3 is tied low
in table 7-2. Forcing its installed vector reaches 1002c566, writes 5a5a
to 301003f0 at 1000cf5c and executes an unconditional self-branch at 1000cf5e.
The check requires the marker and three visits to that branch. This is an
expected terminal path, not a successful return or evidence that the line
fires on hardware. It does not establish a cause for disconnects.

`build/cm4-atlas/irq-sites.csv` groups handler memory accesses by channel,
PC, direction, address and width. `irq-results.csv` counts instruction hooks
and sampled SP delta including the harness's synthetic 32-byte frame and
alignment. These are not cycle counts or worst-case stack bounds. The test
does not exercise hardware exception entry, source assertion, priority,
nesting, on-air traffic or physical IRQ delivery.

[Physical IRQ sweep](irq-probe/README.md): 11 of 13 selected lines had
measured completions on a live PAN connection. IRQ3 was excluded.
