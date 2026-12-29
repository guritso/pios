# H4 block reassembly and CM4-assisted TCP verification

Isolated VITA IV RAM image
`7fc58be06d7f44eec1e1d8c08f8b57719c177e46c78b7ad5f49f9893ccb86d2c`.
Use the [TCP integration](../lwip-rx/README.md) build procedure with
this `pan.patch` and `sum.inc`, the previous `../lwip-rx/tcp_rx.h` and
the same [controller producer](../rx/README.md). Apply the patch to the
IRQ-based snapshot, not on top of the earlier patches. No change to
the shared build dependencies.

The new parser looks up the H4 type and length, then copies the largest
contiguous part of a record from the current slot. If the length spans
two slots it reads the low byte from the previous partial record. It
retains the original 1700-byte cap, consumes oversized records without
dispatch, and can handle multiple records per slot. The record base is
word-aligned with room for BTstack's pre-buffer. Whole slots contribute
the controller's sum; mixed records can require local slice sums.
Checksums still use the synchronous one-shot pbuf binding described in
the TCP lab. A missing tag forces local verification.

`bt regs` snapshots counters and cycles the next mode in one boot:

| Mode | H4 parsing | TCP input checksum |
|---|---|---|
| 0 | byte | local |
| 1 | block | compare, return local |
| 2 | block | CM4-assisted |
| 3 | block | local |
| 4 | byte | CM4-assisted |

`parse` now times the H4 loop, copying, joining sums and identifying
candidates, stopping before each BTstack callback and restarting after
it. `prep` times tag handling and pbuf binding. `ticks` times the TCP
checksum wrapper. Charge all three in every mode. These spans exclude
the initial hardware-slot copy, general BTstack/lwIP work, scheduler
and controller cost. They include timer overhead and other H4 traffic.
The timing boundary is wider than in the preceding experiment; compare
modes within this image. Neither the byte loop nor the local control is
a cycle-identical build of the uninstrumented kernel.

## Offline checks

Run `dual.py` as in the TCP lab. The linked guest test uses the real
mailbox, Ethernet and lwIP TCP input with a simulated BTstack handoff.
Twelve cases exercise five modes, missing metadata, changed IP header,
all splits around the five-byte ACL header, noise, a split HCI event,
an oversized record and mixed records. Each valid TCP segment reaches
the closed-port reset path; the deliberately broken checksum does not.

## Hardware, 2026-12-21

USB RAM boot, BT ready in 247 ms. Four startup probes missed before SSH.
[Ten intervals](rounds.csv) in order 0 through 4 twice. Each ran 80 ICMP
requests with 128-byte payload and requested 25 ms spacing, then one
`speedtest http://10.42.77.1:8080/speedtest-1m.bin`. All 800 replies
and ten HTTP 200 responses with 1,048,576 bytes. Counters from calls
onward are cumulative except rate. SSH traffic is included; first local
interval includes startup. Sum deltas per mode, divide by 25.985 ticks/us
and by TCP call count. Totals use unrounded values.

| Mode | Calls | Parse us | Prep us | TCP us | Total us/call | KiB/s |
|---|---:|---:|---:|---:|---:|---|
| 0 byte local | 1556 | 375.94 | 2.86 | 48.54 | 427.33 | 73.5, 73.3 |
| 1 block compare | 1531 | 91.25 | 10.68 | 51.45 | 153.37 | 74.7, 74.0 |
| 2 block CM4 | 1567 | 88.76 | 10.51 | 6.13 | 105.41 | 73.1, 68.9 |
| 3 block local | 1566 | 65.99 | 2.81 | 50.65 | 119.45 | 74.5, 68.4 |
| 4 byte CM4 | 1531 | 405.45 | 10.31 | 5.17 | 420.93 | 74.6, 73.5 |

Block local vs byte local saved 72.05% of timed work. CM4 then saved
11.75% relative to block local, or 75.33% combined vs byte local.
Block CM4 measured 105.37 and 105.44 us separately. Byte CM4 only
saved 1.5% vs byte local. This is neither system CPU use nor link speed.
All 1531 comparisons matched; 3098 direct calls covered 4,332,739 TCP
bytes. No enabled-mode local fallbacks, nonzero TCP results, TX errors,
full queues, late IRQ30 completions or TCP drops in the measured runs.

Throughput was substantially below the prior boot (~222 KiB/s) even
with byte parsing and local verification. A separate post-run local GET
without preceding ping measured 73.3 KiB/s. Arch Wi-Fi was at 5240 MHz;
two post-run controller samples reported RSSI -57 and -59, quality 75
and 143, failed 0. No over-air packet type trace. The cause is unresolved;
this boot cannot isolate build effects from link conditions. Recheck a
previous image under matched conditions before promoting the change.
Shutdown requested via SSH; PAN subsequently went down.
