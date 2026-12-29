# What the VITA IV established about M4 memory and timing

All observations here were made on the physical SC6531E VITA IV on
December 21, 2026. The isolated bank tests stopped the stock Bluetooth
controller. The extension, interrupt and callback tests below instead ran
**with the stock controller and PAN traffic**. The distinction matters:
a location that stores a value with the radio stopped is not free RAM
during a connection.

## Address decode and independent storage

- The ARM9 saved and restored pairs of words at host offsets
  `040/440`, `1f4/5f4`, `324/724` and `3e4/7e4` relative to
  `0x30100000`. In both write orders, ARM9 and M4 saw different
  complementary markers at the low and high address; the M4's
  `0x50000000 + offset` view matched the low address. These eight
  trials reject a simple 1 KiB mirror *at those pairs, in that
  configuration*. They do not establish total capacity or decode under
  live H4 traffic.
- A worker executing from pSRAM snapshotted 40 KiB of low M4 memory,
  wrote a unique pattern per word across the whole range, verified it,
  repeated with complemented patterns in reverse order, then restored
  and checked the snapshot. No restoration mismatches were reported.
  Readable addresses by themselves had overestimated the usable range.

| M4 byte range (inclusive) | Word comparisons over both passes | Mismatches |
| --- | ---: | ---: |
| `0000..47ff` | 9,216 | 0 |
| `4800..57ff` | 2,048 | 0 |
| `5800..7fff` | 5,120 | 0 |
| `8000..9fff` | 4,096 | 4,096 |

Only the lower **32 KiB** retained independent patterns. The upper result
is consistent with writes being ignored in this configuration; it does
not distinguish absent RAM from a bank owned elsewhere. In particular,
retain the documented calibration area and do not borrow cache banks.
The NOR was not the subject of either test.

The core reported CPUID `0x410fc241` (Cortex-M4 r0p1); DWT_CTRL read
`0x4f000001` after enabling trace, but CYCCNT did not advance. A
standalone SysTick calibration gave about 25.983 MHz against the ARM9
timer; 64 pSRAM pings averaged 22 µs (22–23 µs). These are measurements
of the isolated setup, not a stock-radio clock guarantee.

## The 64 KiB extension

Instead of allocating the stock image tail, PiOS moved the start of the
controller pSRAM reservation down 16 ARM9 pages and kept its upper bound
fixed. The chip mapping read back offset `0x364000`, size `0x4c000`.

| PAN allocation (end exclusive) | ARM9 range | M4 range |
| --- | --- | --- |
| Stock 240 KiB reservation | `14364000..143a0000` | `10000000..1003c000` |
| Additional 64 KiB | `143a0000..143b0000` | `1003c000..1004c000` |
| ARM9 stack | `143b0000..143c0000` | Outside the controller window |

After the ARM9 initialized an expected pattern, the M4 scanned, changed
and restored every one of 16,384 aligned words while PAN ran.
The run completed 160/160 pings and four 1 MiB HTTP downloads with a
median of 227,530.5 B/s; at least nine full write/restore pass-equivalents
completed. ARM9 did not reread the extension. This validates M4-private
storage in that region, **not** a cache-coherent writable heap between
CPUs. A separate [RX classifier](speed-ab/README.md#receiving-and-checking-a-packet)
ran from the beginning of the extension on 20,426 tagged H4 slots,
establishing instruction fetch at that location, not throughout the bank.

## Interrupts and bounded work

[IRQ samples](irq-probe/samples.csv) count handler **completions**, one
1,000 ms window per line per workload. Nothing was forced. Eleven of
the 13 selected lines had completions; IRQ12 and IRQ27 had none in these
windows, IRQ3 was excluded. The four Bluetooth timers stayed near 800/s.
During the ping sweep IRQ8 rose from 1 to 118/s and IRQ9 from 0 to 78/s;
621/621 pings returned across the wider test interval. SysTick sums
include calls, returns and any nested work. These windows were not
simultaneous: do not add them up as processor utilization.

[Callback budget samples](budget/samples.csv) use five ordered 600 ms
windows per workload: 0, 32, 128, 512, then 0 synthetic add/XOR
iterations per callback. At 512 iterations the M4 finished 2,345 blocks
without added traffic, 2,161 with ICMP and 1,616 during HTTP. That is
2,001,067, 1,844,053 and 1,378,987 **synthetic iterations/s**,
respectively. The 1 MiB transfer completed in 4,636 ms across the sweep
and surrounding time. No worst-case callback gap, spare CPU fraction or
packet-processing rate was measured.

## Historical image identifiers

SHA-256 prefixes identify the temporary ARM9 RAM images used above;
the files themselves are not distributed.

| Address pair test | IRAM write/read | Live window scan | IRQ sampler | Work budget |
| --- | --- | --- | --- | --- |
| `7ad9d4986662` | `c1445cbc744f` | `7f21758ad230` | `6376187a383a` | `3fd94a30a768` |
