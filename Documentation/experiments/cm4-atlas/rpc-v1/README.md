# A separate single-flight ARM9 to CM4 RPC experiment

RAM-only ARM9 `8dd507151de21b29585c9e04f5846eda2635d298b9b47892bec88f8fddb0ebf1`.
Starting with [link v1](../link-v1/README.md), apply rpc.patch and copy
rpc.inc into net/pan. Concatenate ../link-v1/worker.S and service.S
in that order and build as worker.S at 0x1003c000. Run this directory's
embed.py before a clean ARM9 build. Use this instrument.py with the
previous rx.bin and publish.bin in the isolated loader. Slot A04 now
points to Thumb 1003c0c1; the RX worker remains at 1003c000. Code and
mailbox use the added region, not the original controller tail.

## Contract

The boot-time zeroed mailbox at ARM9 143a3000 / CM4 1003f000 is
128 bytes. All integers are little-endian 32-bit. No shared pointer,
dynamic allocation, new IRQ or use of H4 TX for this service.

| Offset | Owner | Data |
|---:|---|---|
| 0 | ARM9 | request ID, zero idle, unique for this run |
| 32 | ARM9 | operation (11 hex echo, 12 hex unfolded halfword sum) |
| 36 | ARM9 | byte count; echo requires 4, sum allows 0–56 |
| 40 | ARM9 | up to 56 bytes, odd final byte zero-extended |
| 96 | CM4 | completed ID |
| 100 | CM4 | result |
| 104 | CM4 | status (0 success, 1 invalid) |

ARM9 cleans/invalidates the two data lines and drains writes before
publishing the request line. Only the controller writes the reply line;
ARM9 invalidates its clean copy before observing it. The controller
checks for unmasked thread context before servicing at most one pending
request in the original pre-sleep callback, uses DMB for ordering and
tail-calls the original function. DMB alone does not ensure coherence.
The test checks actual visibility with changing requests and results.

When RX compare or assisted mode is enabled, pan_poll offers a job
at most every 25 ms, checks at most once per observed millisecond and
stops after 1024 requests. No synchronous waiting. ID mismatch is
ignored. At 500 ms or on a bad result, reject further submissions for
the rest of this boot. No ID recycling or support for live controller
resets. Peak is time to observation in scheduler milliseconds, not CM4
execution time. This transport carries synthetic test inputs, not sockets.

Run dual.py as in link v1. The ARM9 fixture models visibility at the
cache-maintenance calls and uses the actual CM4 pre-sleep dispatch.
112 alternating requests cover 56 echoes and lengths 1 through 56.
Also tested an old completion, timeout across timer wrap, late reply,
three invalid requests and stock HCI operation. The 24 prefix and 13
linked RX cases run with both hooks installed.

## VITA IV: pSRAM visibility trial

Boot confirmed BT ready in 247 ms. [Nine transfers](psram.csv) using
the speed-ab protocol, 120/120 measured ICMP replies, nine HTTP 200
responses of 1 MiB. At the first snapshot (before enabling requests),
one bad TCP checksum and one eventual TCP drop; neither count increased
in enabled modes. Compare and assisted TCP paths showed no mismatch.
The ARM9 verified replies 1–32. Peak time to observe a valid result was
222 ms. ID 33 reached the 500 ms deadline; service remained quarantined
at the final snapshot. This does not isolate controller cache visibility,
scheduling or the direction of failure. Do not infer sustained RPC
throughput from the later downloads. Shutdown requested, PAN went down.

## Shared slot control

The `slot/` variant uses ARM9 `e4939cf4247e84b123252bd322d965cbfab3d02df649b226cd9ee8a59e31ed0c`.
Apply slot/rpc.patch to link-v1 instead of rpc.patch. Use slot/rpc.inc,
slot/service.S, slot/embed.py and slot/dual.py with the same instrument.py.
The service entry stays at 1003c0c0. The same bounded input format at
30100400 now temporarily borrows the idle H4 TX slot without a doorbell.
No simultaneous HCI send is allowed. The ARM9 publishes 1 at +329.
The controller reads TX only, writes result at +324, status at +328,
low 16 bits of ID at +322 (IDs 1–1024), DMB and clears +329. The
host checks the reply before restoring RX tagging. While pending,
RX slots use local checksums. Timeout releases TX but disables metadata
for this boot; any late read of TX cannot write to TX or cause a new
RPC. This is a diagnostic tradeoff, not a dedicated high-rate channel.
Unicorn covered the 112 requests, busy host, late result and invalid
operations, plus the RX suite. The test models the shared fields.

Physical slot boot: Bluetooth ready in 247 ms. Five startup pings missed.
[Measurements](slot.csv): all 120 measured replies and nine 1 MiB
HTTP 200 transfers. Median rates from integer bytes/s were 1.8193 Mb/s
local, 1.8204 compare and 1.8185 assisted. The RPC workload started
after the local group and ended during the assisted group. At the
compare snapshot 893 submitted, 892 completed. Final 1024/1024 (512
echoes, 512 sums), zero result errors or timeouts, 18 ms peak observed
delay. One RX token mismatch (not an RPC failure) caused metadata
rejection. Local TCP calls increased by 324 during enabled groups;
2041 TCP comparisons and 2315 direct verifications, no mismatches or
bad checksums. No TX errors or TCP drops. Shutdown requested over SSH.
This demonstrates a low-rate request/reply path; it does not establish
cache coherence, sustained RPC capacity or reliable socket transport.
