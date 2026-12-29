# Relocating the controller pSRAM reservation

RAM-only VITA IV lab. The stock controller tail remains reserved.
Move the **whole** controller reservation down 16 ARM9 pages. Keep the
same upper bound and all existing controller-relative addresses.

| Range (exclusive end) | ARM9 | CM4 |
|---|---|---|
| Original controller allocation after move | 14364000–143a0000 | 10000000–1003c000 |
| Extra 64 KiB | 143a0000–143b0000 | 1003c000–1004c000 |
| ARM9 stack | 143b0000–143c0000 | outside |

`app_mem_reserve` already uses BT_RAM_BASE for the page pool limit.
The last 16 formerly allocatable pages now back the displaced start
of the controller. This is not extra physical RAM. The lab requires
the board to read back 364000 and 4c000 from the two mapping registers.
The ARM9 fills each extra word with its expected CM4 address before
cache maintenance and controller release. It never accesses the new
region again. No assumption of coherent writable caches is required.

The verified version publisher from `../pair` supplies the pre-sleep
trampoline. `scan.S` checks one word per eligible callback. Phase 1
compares each word without writing. `bt regs` permits phase 2 after
at least 65536 bytes of progress. Phase 2 checks the address pattern,
writes its bitwise complement, reads that back, restores the original
and checks the complement read. A subsequent pass rechecks restoration.
A mismatch clears the phase and freezes the cursor. The shared version
bytes +324 and +329 are repurposed only after version consumption.
The byte count wraps after 4 GiB. The transition snapshot precedes the
mode store and can include a few more read-only callbacks. Count full
phase 2 laps conservatively. The test does not establish execution from
this range, writeback to ARM9, or behavior over controller resets.

## Reproduction

Apply `window.patch` on top of the [block lab](../fused-rx/README.md)
in a temporary build. Keep block parsing with local TCP checksums.
Build scan.S at E4 (entry scan) and ../pair/publish.S at 1000cccc
(entry publish), as in the pair lab. Pass scan.bin and publish.bin
to this directory's instrument.py in the isolated RAM loader instead
of the RX probe. Never replace the queued image. ARM9 image SHA-256
`7f21758ad2309cf9f35b074a920e9ffefc526bde7a035e366e8415423232403f`.

`uv run --no-project --with unicorn python -B "$LAB/dual.py" "$NET" "$ROM"`
from that build uses this directory, the cm4-net build and verified ROM.
Unicorn executes linked ARM9 allocator code and the instrumented stock
CM4 boot with a modeled extension, both passes, HCI responses and an
injected bad word. No physical mapping is inferred from emulation.

## Physical run, 2026-12-21

Verified USB boot, mapping readback 364000/4c000, Bluetooth ready
after 247 ms. Five early pings missed before SSH. First `bt regs`
advanced to phase 2 at 236168 bytes (three full read-only laps).
Four rounds of 40 ICMP requests at 25 ms, payload 128, and one GET
of `http://10.42.77.1:8080/speedtest-1m.bin` per round:

| Replies | HTTP 200 bytes | ms | B/s | CM4 cursor bytes | Phase |
|---:|---:|---:|---:|---:|---:|
| 40 | 1048576 | 4611 | 227407 | 364904 | 2 |
| 40 | 1048576 | 4606 | 227654 | 493512 | 2 |
| 40 | 1048576 | 4604 | 227753 | 629900 | 2 |
| 40 | 1048576 | 4628 | 226572 | 767396 | 2 |

Median 227530.5 B/s (222.20 KiB/s, 1.820 Mb/s). After the rounds
the cursor reached 835508, then 967268, still phase 2. Even counting
only from 364904 there were nine full 64 KiB equivalents of phase 2
progress without stopping on a mismatch. All 16384 aligned addresses
were exercised. One queue-full event, zero TX errors, TCP drops or
late IRQ30 completions. Shutdown requested via SSH.

The current compact prototype ELF spans 0x7e20 bytes including BSS
at a synthetic base. This region is large enough by size, but a real
port still needs relocation, stack space, a communication contract,
and a verified way to execute from the extended range. For now it is
a candidate for CM4-private storage, not a coherent shared heap.
