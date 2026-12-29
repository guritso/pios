# PAN speed recheck on VITA IV (2026-12-21)

The [first block test](../fused-rx/README.md) saw 68.4–74.7 KiB/s,
including byte/local mode. The [earlier image](../lwip-rx/README.md)
had reached about 222 KiB/s. Repeat in sequence on the physical handset
with the same local Arch PAN HTTP server and the original binaries:

* previous: `167870818236958c87e97b66926a1a6cf453a85daff796f59062d656f179a9f7`
* block: `7fc58be06d7f44eec1e1d8c08f8b57719c177e46c78b7ad5f49f9893ccb86d2c`

Both use the same CM4 `rx.bin` and `publish.bin` and stock Bluetooth
controller. The operator was asked to keep the handset near the adapter
and stationary. This is two sequential boots, not a controlled RF test.
Wi-Fi on Arch reported 5240 MHz. No radio settings changed in the lab.

Run `bench.py previous` or `bench.py block` once on a fresh boot from
the appropriate isolated lab with its SSH `perf.py` on PYTHONPATH.
Start at mode 0. Each group begins with 40 pings (128-byte payload,
25 ms requested interval) then three 1 MiB HTTP GETs via PiOS speedtest.
`bt radio` returns the latest controller sample, not a transfer average.
`bt regs` snapshots counters and selects the next group. Modes 0, 1, 2
use local, compare, and assisted TCP verification. Mode 0 uses byte
parsing in both images; only the block image switches to block parsing
for modes 1 and 2. Record integer bytes/s as reported by speedtest;
divide by 1024 for KiB/s or multiply by 8/1,000,000 for decimal Mb/s.
The device's displayed KiB/s field truncates. These are application
payload rates, not on-air Bluetooth signaling rates.

## Results

| Median | Previous KiB/s | Block image KiB/s |
|---|---:|---:|
| Local (0) | 222.90 | 221.88 |
| Compare (1) | 223.58 | 222.42 |
| Assisted (2) | 222.71 | 221.74 |
| All nine | 222.90 | 222.37 |

[Previous](previous.csv) vs [block](block.csv): 1.8260 vs 1.8216 Mb/s
overall, -0.24%. Assisted medians alone were 1.8244 vs 1.8165 Mb/s
(-0.43%). All 18 downloads completed. All 240 measured pings replied;
startup probes separately returned 3/5 and 0/5. All 18 post-download
samples showed quality 255 and failed 0. This differs from two low
post-run quality samples on the slow boot, but is insufficient to
attribute the slowdown to link quality or a Bluetooth packet type.
The exact same block image can reach the earlier rate. This is not a
guarantee for every boot or a statistical equivalence test.

[Block image timing](timing.csv) adds modes 3 and 4 after the comparison,
each with another 40/40 replies and three complete GETs. B_s holds the
three integer rates; counters are cumulative, rate is ticks/ms. Sum
deltas of parse, prep and ticks, divide by 25.985 and by delta calls.
As in the block lab, these are instrumented ARM9 spans including control
traffic, not whole-system utilization. Byte/local: 413.93 us/call;
block/local: 111.56; block/CM4: 97.63. Combined reduction 76.4%;
incremental CM4 reduction vs block/local 12.5%. Compare: 2334 matches,
no mismatches; 4678 direct calls including byte/CM4. Both images
reported no bad TCP sums, TX errors or TCP drops at the final snapshot.
Shutdown requested over SSH after each boot.
