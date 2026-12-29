# VITA IV: isolated CM4 Atlas batch, 2026-12-21

Temporary ARM9+CM4 image SHA-256
`7ad9d4986662b3ed5834b104c199bddde5db6eeab3d1e573e95dd522ea3229ec`.
Chip ID 65620001, CPUID 410fc241. No Bluetooth controller, PAN or SD
workload ran during these probes. The normal controller firmware was not
patched. The standalone benchmark uses pSRAM for requests and results,
independent of the shared memory being tested. It requests board power-off
five seconds after reporting completion. USB log ended with `CM4B done=1`.
The regular USB watcher was restored; two subsequent handshake attempts
failed before FDL1. No second image load was confirmed.

## Address decode

ARM9 saved two words at `30100000 + off` and `30100400 + off`. In each
round it wrote `x = 639b7125 XOR (off << 9) XOR (round * 03527543)`
and its complement, respectively, then cleaned/invalidated the cache.
Round 0 wrote high last, round 1 low last. The host read both; CM4 used
guarded loads at both addresses plus `50000000 + off` before the host
restored and checked the originals. Only comparisons were logged.

| off | high offset | ARM9 low/high | CM4 low/high/local | restored |
|---|---|---|---|---|
| 040 | 440 | x / ~x | x / ~x / x | both rounds |
| 1f4 | 5f4 | x / ~x | x / ~x / x | both rounds |
| 324 | 724 | x / ~x | x / ~x / x | both rounds |
| 3e4 | 7e4 | x / ~x | x / ~x / x | both rounds |

These results reject a simple 1 KiB mirror for all four pairs under this
mapping, including the proposed counter overlap. They establish neither
total capacity nor unused storage. They do not test writes by both CPUs,
other offsets, or decode changes under stock firmware. Both mirrored and
linear Unicorn fixtures passed 76 requests each before the physical load.

## Read-only sampling

- 64 pSRAM pings averaged 22 us (22–23 us). SysTick measured approximately
  25.983 MHz against the ARM9 timer. No change to clock controls.
- ICTR=0 (first group, at most 32 external interrupts), MPU_TYPE=0
  (no MPU regions reported), SCR=0. This is not the stock sleep state.
  DWT_CTRL=4f000001 after the benchmark's trace enable attempt; CYCCNT
  did not count. DWT_FUNCTION0..3 = 0, 200, 0, 0 (hex). FUNCTION1 bit 9
  is LNK1ENA, indicating second linked comparator support. No watchpoint
  was armed or triggered.
- 505000d4=0, 52700200=58, 52700000=0, 50500000=0 (hex).
  Both 50300000 and 50600000 returned zeros at offsets 00,14,18,1c,
  40,50,54,58,60,64,6c. No reported faults. These samples do not
  identify a clock divider, distinguish unimplemented reads from real
  zeros, or establish cache state.
- Read success mask 0fffffff: the 12 register reads above and guarded CM4
  word loads at 0400, 2c00, 47d8, 4800, 57fc, 5800, 5c00, 6800, 6c00,
  7000, 7800, 7ffc, 8000, 8ffc, 9000, 9ffc all returned without a fault.
  No IRAM contents were logged. This is not a write/readback or independence
  test. Keep calibration, tags and switched banks reserved.

## Independent IRAM storage — VITA IV, 2026-12-21

**32 KiB passed in this standalone boot.** The controller was not running
Bluetooth. ARM9 USB image SHA-256 `c1445cbc744f04ac1dcba7220b4bc3fe62c2c43477d66ee9bfa79b27bf6a2e66`,
embedded CM4 payload `7da9e2d156524cedaa19ad3fa3253ec696c2cf322268c611b769471bff2f0a74`.
The worker runs from pSRAM at 1000b108, initial
MSP 10034000, VTOR relocated to 10001000 before modifying low memory.
ARM9 clears the first 22 KiB and installs the reset vectors before boot.
Restoration refers to the snapshot **after** that setup.

The worker snapshots 10,240 aligned words at 10014000, then fills all
40 KiB before verifying every word. For byte address A, the first pattern
is `a53c1e87 XOR (A * 9e3779b1 mod 2^32)` in ascending order. The second
is its complement in descending order. Different addresses get different
patterns. Reversing write order exposes simple aliases in both directions.
The worker restores the snapshot, verifies it and clears the saved copy.
Only counts and 256-byte failure masks are returned. The archived worker
is not for use alongside live controller firmware.

| CM4 address (inclusive) | Compared words over two passes | Mismatches |
|---|---:|---:|
| 0000–47ff | 9,216 | 0 |
| 4800–57ff | 2,048 | 0 |
| 5800–7fff | 5,120 | 0 |
| 8000–9fff | 4,096 | 4,096 |

All 128 low pages passed; all 32 high pages failed. No reported faults,
blocked stores or restoration mismatches. `done=1` indicates successful
completion and restoration, not that every bank passed. The three prior
Unicorn fixtures yielded 40 KiB passing for independent storage, 24 KiB
for an upper 8 KiB mirror onto the first 8 KiB, and 32 KiB for an upper
8 KiB ignoring writes. The physical result matches the last signature
but does not determine whether the bank is absent or owned elsewhere.

This supports the manual's 32 KiB cost-down layout as a candidate. It
does not identify the physical cache partition. The prior read-only
success at 9ffc did not establish storage. Keep 4800–57ff reserved for
calibration; the 10 KiB at 5800–7fff is not proven available with caches
and radio active. No stock coexistence capacity follows from this run.
