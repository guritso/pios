# One stateful UDP application on the controller

RAM image `73d30b45baf49abbe58e0b4679cbb4ce1e50e891b42155e20709a9b1d25c4746`.
Apply udp.patch to the [ICMP lab](../rpc-icmp/README.md), replace
net/pan/rpc.inc, use this service.S, embed.py and dual.py with the
previous build and isolated loader procedure. The combined worker is
524 bytes. Use `python -Bu bench.py udp` with the same perf.py and origin.

```
Arch gateway UDP -> ARM9 lwIP :42424 -> RPC 0x21 -> CM4 session
                 <- ARM9 udp_sendto  <- decision + running sum
```

The controller owns the application session, not a UDP PCB. IPv4,
checksums, routing, UDP binding, filtering and packet allocation remain
on ARM9. In modes 1 and 2 only, accept 16-byte requests from the current
gateway. This is a diagnostic peer filter, not authentication. Each
message is four little-endian uint32 values: verb, nonzero session ID,
sequence, operand. Replies contain decision (0 reject, 1 accept, 2 exact
retry), session ID, sequence and sum (zero for rejects).

Open (1) starts at sequence 0. Add (2) adds the operand modulo 2^32.
Close (3) preserves the sum. Enforce the same IPv4, UDP source port and
ID and strictly consecutive sequence without rollover. An exact retry
of the most recent command returns its previous sum without applying
it again. After close, retain the last response until a new ID opens
or the session expires. A changed link epoch or 10 seconds since the
last accepted command invalidates the state on the next request.
Time is unsigned ARM9 milliseconds, with a single-wrap elapsed test.
The protocol supports one client and one outstanding request.

ARM9 copies the tuple, epoch, time and message into 32 bytes at lane
offset 40. CM4 keeps nine words at 1003d000 in the pre-zeroed extension.
Only CM4 accesses that state after boot. It publishes decision at +108
and sum at +100 before the completed ID. No shared pbuf or pointer.
If the lane is busy, UDP drops the request for client retry; ICMP can
fall back locally. A pending RPC abandoned on disconnect fences the
lane until reboot. No recovery across a live controller reset.

Visible dual Unicorn exercised 19 UDP transitions, including a changed
IP, source port, nonce, duplicate with altered operand, lost close reply,
sequence gap, sum and timer wrap, expiry and epoch change. It ran the
112 ICMP headers, lane faults, 24 prefix and 13 linked RX cases too.
The UDP harness calls the linked ARM9 RPC functions and CM4 callback;
the physical test exercises lwIP and real datagrams.

## Physical VITA IV, 2026-12-21

RAM boot, Bluetooth ready in 247 ms. One of seven startup probes
returned. Once connected, 120/120 host probes and 18/18 PiOS pings
returned. [Nine 1 MiB GETs](speed.csv) all returned HTTP 200. Medians:

| Mode | Additional UDP workload | B/s | Mb/s |
|---|---|---:|---:|
| Local | None | 225451 | 1.8036 |
| Compare | 42 exchanges per GET | 222674 | 1.7814 |
| Assisted | 42 exchanges per GET | 221218 | 1.7697 |

Each enabled group included a separate functional session: open,
wrong source port, sequence gap, add, exact retry, changed operand
at the same sequence, close and post-close add. Each loaded session
opened, added 1 through 40 (90 ms between calls plus response time)
and closed with sum 820. The host launched UDP alongside each SSH
speedtest; the two intervals need not coincide exactly. No client
retransmission was needed. In total 258 valid operations, 8 intended
rejects and 2 deliberate repeats. With the 12 ICMP jobs this gave
280/280 RPC completions, 18 ms peak time to observation. No drops,
stale tags, checksum disagreements or late IRQ30 completions.

### Interleaved workload check

Run paired.py immediately after bench.py. With assisted RX fixed, the
[additional eight GETs](paired.csv) alternated in ABBA ABBA order.
Median without UDP: 227851.5 B/s (222.51 KiB/s, 1.8228 Mb/s); with
UDP: 226304 B/s (221.00 KiB/s, 1.8104 Mb/s), 0.68% lower. Four runs
each cannot isolate CPU cost or RF variation. The load adds PAN traffic
as well as controller work. The first idle transfer was the slowest.

The four additional sessions returned 168/168 replies without client
retransmissions. Final counters: 448 RPCs completed (436 UDP and 12
ICMP), peak observation 19 ms, no RPC errors or stops, no UDP or TCP
drops, no queue-full events or late IRQ30. Shutdown requested over SSH.
This tests a single application session, not a general UDP socket ABI.
