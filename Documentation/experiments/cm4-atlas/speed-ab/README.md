# Packet work versus HTTP throughput

On December 21 the instrumented VITA IV spent less ARM9 time
reassembling H4 records and checking TCP input, but the matched downloads
did not get faster. The important comparison is **host work per call**
versus **application bytes delivered per second**. The data below are
from physical RAM images on an Arch Bluetooth NAP unless marked replay.

## Receiving and checking a packet

The M4 can publish an unfolded checksum for the current H4 slot *before
the stock RX notification*. The ARM9 consumes the length, freshness
token and sum while it still holds the same slot. It can join split H4
records/ACL fragments, adjust for packet headers and verify eligible
TCP segments without re-reading all payload bytes. Unsupported layouts,
missing or stale metadata use normal local verification; lwIP still
checks the IPv4 header. BTstack remains responsible for reassembly and
BNEP, not the classifier. See [ARM9 checksum binding](../../../../net/pan/sum.inc)
and [the M4 worker](../../../../net/cm4/worker.S).

| Stage and recorded data | Physical finding | What it does **not** show |
| --- | --- | --- |
| [H4 partial sum](../rx/rounds.csv) | 15,368 tagged slots (4,629,034 bytes), 7,683 checked locally, no discrepancy. Measured `rx_sum` time was 14.392 µs/slot locally vs 1.351 µs consuming the M4 result. | This diagnostic still checked traffic in lwIP; it excluded transport copies and M4 execution. |
| [lwIP TCP input](../lwip-rx/rounds.csv) | 3,065 comparisons matched; 3,065 more used the derived result, covering 4,275,730 TCP bytes. In mixed traffic the measured check plus preparation went from 48.48 to 41.50 µs/call. | End-to-end HTTP stayed between 221.4 and 223.3 KiB/s. Corrupt segments and missing tags were injected in emulation, not on the board. |
| [Classifier in expanded pSRAM](../exec-rx/speed.csv) | Only the worker at `0x1003c000` emitted its tag: 20,426 tagged slots, 10,211 checked class/sum pairs matched. | Instruction fetch at this address does not prove a coherent host/M4 shared heap. |
| [Freshness and BNEP offset](../link-v1/speed.csv) | 2,339 TCP comparisons and 2,334 direct uses, 159 token wraps; median 223.09 KiB/s local vs 222.95 assisted. | The rolling token protects one slot lifetime, not arbitrary delayed requests or controller resets. |

The eligibility checks are deliberately narrow: unfragmented IPv4 with
a 20-byte header on recognized BNEP frames. The ARM9 matches the
candidate to the specific synchronous lwIP packet before using its sum.
The diagnostic selection is not an advertised speed increase.

## Matched downloads

Two successive boots of the same handset used the same local HTTP object
and CM4 checksum producer. Each group began with 40 ICMP requests
(128-byte payload, 25 ms requested spacing), then three 1 MiB GETs.
All 18 downloads completed; all 240 measured pings replied. These are
delivered HTTP payload rates, not radio signalling or an M4 TCP benchmark.

| Median KiB/s, using integer `bytes_s` | [Previous parser](previous.csv) | [Block-parser image](block.csv) |
| --- | ---: | ---: |
| Local checksum | 222.90 | 221.88 |
| Compare local and remote | 223.58 | 222.42 |
| Assisted | 222.71 | 221.74 |
| All nine downloads | 222.90 | 222.37 |

Both images use byte parsing in the local group; only the newer one
uses block parsing in its compare/assisted groups. Despite 255 quality
and zero failed contacts in every post-download sample, this was not
a controlled RF experiment. The [first run of the identical block
image](../fused-rx/rounds.csv) achieved only 68.4–74.7 KiB/s, including
local mode. The repeat rules out a fixed throughput ceiling in that
binary; it does not identify the cause of the slower boot.

[Timing in the second boot](timing.csv) separates the useful changes:
**413.93 µs/call** for byte parsing + local checksum, **111.56** for
block parsing + local checksum and **97.63** for block parsing + M4
assistance. Most of the saving came from copying contiguous H4 spans on
ARM9. The spans cover parsing, preparation and verification, include
instrumentation and control traffic, and exclude M4 time, the initial
mailbox copy and the rest of BTstack/lwIP. They are not CPU utilization.

## The transmit counterexample

An earlier shadow check matched 992 outbound IPv4 headers without
changing the packet. When the M4 **supplied** the actual TX header sum,
[the single-header trial](../tx/rounds.csv) used 4.975 µs/header locally
vs 13.280 µs of ARM9 work with staging and polling. These numbers exclude
scheduler waits; the **observed** remote completion averaged 356.3 µs,
with a 36.48 ms maximum. In [the two-header queue](../pair/rounds.csv),
local, immediate and paced modes cost 5.93, 22.61 and 31.12 µs/header
in mixed traffic. Only 28 of 1,952 mixed-traffic requests carried a pair.
Batching rarely applied, and fewer shared reads did not make a 20-byte
checksum cheaper. These TX schemes were research builds, not the normal
IPv4 TX path.

## Recalculate the rates

From the repository root; no handset, private images or extra packages
are needed:

```sh
python3 - <<'PY'
import csv
from pathlib import Path
from statistics import median
base = Path("Documentation/experiments/cm4-atlas/speed-ab")
for name in ("previous", "block"):
    with (base / (name + ".csv")).open() as f:
        rows = list(csv.DictReader(f))
    rate = median(int(row["bytes_s"]) for row in rows)
    print(f"{name}: {rate/1024:.2f} KiB/s; {rate*8/1_000_000:.4f} Mb/s")
PY
```

For a per-mode median, filter on `mode` (0 local, 1 comparison, 2
assisted). The displayed `kib_s` column is truncated; derive rates
from `bytes_s`. In the two block timing files, modes 3/4 additionally
mean block-local/byte-assisted. Take successive deltas of cumulative
`parse + prep + ticks`, divide by `rate / 1000` (ticks/µs) and by the
delta in `calls`. Totals across unlike images or timing boundaries are
not comparable.
