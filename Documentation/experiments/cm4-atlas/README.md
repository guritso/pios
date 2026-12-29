# SC6531E Cortex-M4 atlas

The VITA IV's Cortex-M4 is the Bluetooth controller, not a second CPU
available for arbitrary ARM9 tasks. PiOS runs a bounded network worker
alongside the original 17.47.4 controller. The atlas records how its
memory and communication path were validated. For the actual split
between CPUs, start with [the integrated PAN path](net-live/README.md).

| Engineering question | Evidence |
| --- | --- |
| Can the controller run extra code and still answer the host? | [First two-CPU replay and physical callback](../cm4-net/README.md) |
| Which addresses are independent, and which can PiOS actually use? | [Physical bank, mapping, IRQ and work-budget tests](physical.md) |
| Did moving packet checksums save time on the host or make HTTP faster? | [RX/TX timing and matched A/B downloads](speed-ab/README.md) |
| Why use a separate mailbox region rather than shared cached pSRAM? | [Request/reply transport comparison](rpc-lane/README.md) |
| How far did UDP, IPv4 and TCP tests move protocol state? | [Endpoint trials, packet-size boundary and compact stack](ip-wire/README.md) |
| Does the integrated system reconnect and keep SSH separate? | [Physical recovery and delayed-poll regression](net-live/README.md) |

## Stock controller map

[regions.csv](regions.csv) gives half-open ranges and their provenance
(manual, driver, reset vector, instruction or literal). Its 42 rows are
landmarks in the IRAM-at-zero configuration, not additive allocations.

| Cortex-M4 view | Interpretation |
| --- | --- |
| `0x0000..0x37d3` | 14,292-byte IRAM image. The controller clears the next 4,100 bytes up to its initial stack pointer (`0x47d8`). |
| `0x4800..0x57ff` | Bluetooth calibration in the device specification; not extension memory. The higher cache/switched bank layout is variant-dependent. |
| `0x10000000..0x100326c7` | 206,536-byte stock pSRAM image. Boot references `0x10036fac` and `0x10037000`: leave the entire remaining 39,224 bytes of the 240 KiB reservation to the controller. |
| `0x1003c000..0x1004bfff` | PiOS's additional 64 KiB on PAN builds, taken from the ARM9 page pool, **not** from unused bytes in the stock image. [Physical mapping](physical.md#the-64-kib-extension). |
| `0x1f000000..0x1f007fff` | Controller ROM. The replay identifies the supported 32 KiB dump by hash. |
| `0x50000000` / host view `0x30100000` | Shared control and mailbox views. H4 size words at host offsets `+0x3f8/+0x3fc`; command and event buffers at `+0x400/+0x5f4`. Sampled addresses refuted a simple 1 KiB mirror, not every possible alias. |

The SC6531E/M device specification (§7.1.5 and table 7-2) describes
alternative cache banks, not an extra pool of free RAM. ROM code selects
both `0x50300000` and `0x50600000` for similar register sequences in
replay. That does not establish their physical cache identities or justify
changing clock/cache controls. A register read returning zero is not
evidence of unowned storage.

## What the baseline files mean

These five files come from **Unicorn running stock firmware**, not the
instrumented controller on a handset:

- [Coverage](baseline/coverage.csv) counts distinct guest read, write
  and instruction bytes (overlap is possible). Reset plus three HCI
  queries executed 274 IRAM, 12,478 pSRAM and 2,064 ROM bytes. A gap
  is neither a permission map nor free space.
- [Tail references](baseline/tail.csv) separates aligned literal matches
  from observed boot stores. Neither boot store dereferenced its pointer.
- [Vectors](baseline/vectors.csv) records the 32 vector slots and 14
  handlers installed at boot. IRQ8 acknowledges an event and IRQ9 handles
  a command; ARM9 IRQ29 (RX) and IRQ30 (TX completion) are different lines.
- [Isolated IRQ results](baseline/irq-results.csv) are forced entries
  with modeled exception context. Thirteen handlers returned to sleep
  and subsequently answered HCI. IRQ3, documented tied low, reached its
  halt marker **only when forced in the model**; this is not a physical
  interrupt or a disconnect diagnosis.
- [Core writes](baseline/core.csv) shows the requested NVIC enable mask
  `0x8fe0170c` and a sleep sequence setting SCR.SLEEPDEEP before WFI.
  The harness did not emulate power gating, priorities, RF or DMA.

## Verification from this checkout

From the repository root, with the [ARM build dependencies](../../../README.md),
LLVM tools and `uv`:

```sh
make check-cm4 ROM=/absolute/path/to/cm4.rom.bin
```

This target builds the current PAN image, runs ARM mailbox tests and
then [a dual-machine replay](../../../tests/cm4/dual.py). The ROM
argument selects **only** the ROM. The [fixture loader](../../../tests/cm4/replay.py)
also expects matching `iram.bin` and `psram.bin` under
`~/Documentos/vita/firmware/bluetooth/`; it checks each input's
SHA-256. These private handset files are not supplied. The harness
injects completion bits, IRQs and time. It checks code paths, not
radio speed, power consumption or cache coherence on a board.

`make check-pan` instead uses a virtual network interface and the ARM9
stack. It needs the sibling application test sources (see `PIOS_APPS`
in the [Makefile](../../../Makefile)), including `speedtest`, and host
network-test dependencies. No hardware timing follows from either suite.

The [image identifiers](image-ids.csv) preserve the full SHA-256 for each
recorded board image or payload. The raw CSVs retain their historical
image and mode groupings. Archived
lab patches and board images are not in this repository; their measurements
can be recalculated from the data, not rebuilt by invoking a missing lab
directory. [Recompute an A/B median](speed-ab/README.md#recalculate-the-rates)
with Python's standard library and no firmware.
