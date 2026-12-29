# Variable UDP messages with a CM4-built IPv4 response

RAM image `059c630376712b3a0b38cd15e403d9e3fb21dff76b9d177b13750d6f7e2c6958`.
Apply ip.patch to the isolated [UDP wire lab](../udp-wire/README.md)
snapshot and replace net/pan/rpc.inc. Use this worker.sh, service.S,
sockets.c, embed.py, dual.py and bench.py with the previous loader and
build procedure. Run bench.py ip, paired.py and check.py in order.
Worker size 1612 bytes. Compiler stack reports: dispatch 80 bytes,
udp_check 8, checksum 0, in addition to the assembly saves and alignment.

```
ARM9 lwIP IPv4 input -> raw callback, port filter and four-entry FIFO
     -> 0x23 lane -> CM4 IPv4 + UDP validation, session and full IP reply
     <- same lane <- IP header, UDP header and variable message
     -> ARM9 RAW_FLAGS_HDRINCL, lwIP routing, BNEP and HCI
```

The two lab ports accept unfragmented IHL 5 UDP/IPv4 packets of 44 to
80 bytes. The existing 16-byte command is followed by 0 to 36 opaque
bytes, returned unchanged. An exact retry must also match their length
and content. A changed suffix at the same sequence is rejected. Other
ports retain their normal lwIP path. The raw callback is after ARM9 IP
input checks: both processors check inbound IP, and unsupported headers
can be discarded before reaching the controller. The controller checks
the IP version, header and total lengths, reserved flag and fragmentation,
TTL, protocol, both addresses, IP checksum, UDP length and checksum
before updating a session. Replies use TTL 64, DF, ID 0, no options,
reversed addresses and ports and freshly computed checksums.

The 128-byte lane now passes packet bytes in place. ARM9 sets expected
source and destination, epoch and time at +8..23, op and IP byte count
at +32..39. The packet occupies +40..95 and +104..127, with completion
ID and status at +96..103. The producer owns both packet spans until
publishing the ID; no reuse until matching completion. Final-word padding
is cleared on both sides. The CM4 uses private session data at 1003d000
and an 80-byte scratch area at 1003d400. ICMP retains the original ABI.
Mode 1 independently checks input checksums, rebuilds both headers on
ARM9 and compares all returned words. Mode 2 sends the controller packet
after route and envelope checks. Timer 2 covers only lane_build, including
comparison overhead in mode 1, excluding RPC, IP input and transmission.

Visible dual Unicorn covered all 37 lengths, odd-byte padding, a changed
retry, malformed IP/UDP fields, invalid lane lengths 43 and 81, untouched
session state after rejection and UDP negative zero. It also ran the
ICMP, linked TCP, prefix and four-session tests. The physical client
checks every returned suffix and source port; each loaded run covers
all lengths across four sessions. It does not capture raw IP headers.

## Physical VITA IV, 2026-12-21

Bluetooth ready after 247 ms. Four of seven startup probes returned;
120/120 measured host probes and 18/18 PiOS pings returned. The [first
nine GETs](speed.csv) all received HTTP 200 and 1 MiB. Median Mb/s:
1.8320 local, 1.6664 comparison and 1.6628 assisted. In the [assisted
ABBA ABBA series](paired.csv), four GETs without UDP had median
228099.5 B/s (1.8248 Mb/s), four with variable UDP 208216 B/s
(1.6657 Mb/s), down 8.72%. There were 550 cumulative ACK replacements.

The first 520 UDP exchanges completed without client retransmission:
514 accepts, four intentional rejects and two deliberate duplicates.
All 164 comparisons matched. At 25985 ticks/ms, lane_build measured
78260 ticks over 164 comparisons (18.36 us each) and 89118 ticks over
356 assisted replies (9.63 us each). This does not isolate total ARM9
work. The separate no-checksum probe was discarded without affecting
the next valid addition. No TCP drops or late IRQ30 at this point.

The [first sweep](sweep.csv) compared fixed 0/36-byte suffixes with
variable lengths (-1), including spacing the requests by 12 ms.
Spacing did not restore the baseline. The two largest fixed trials
were 198443 and 196952 B/s. ACK replacements reached 953. At this
snapshot there were no queue-full events, TCP drops or late IRQ30.

An interval of over two hours separates the first and second sweeps.
The next initial snapshot already showed one bad TCP checksum.
By the first stats sample in [the second sweep](limit.csv), queue-full
events were 276, TCP drops 1, late IRQ30 16 and replacements 1430;
these stayed constant through all eight samples. No attribution to
a particular workload is possible. Suffixes 0 through 20 in steps
of four yielded 225306 to 226866 B/s.

The [upper sweep](upper.csv) showed ACK replacements with 28-byte
suffixes but not 24. [Boundary trials](cap.csv) narrowed the transition:

| IPv4 bytes | UDP payload | HTTP B/s, two runs | ACK replacements per run |
|---:|---:|---|---:|
| 69 | 41 | 226327, 226181 | 0 |
| 70 | 42 | 227210, 224678 | 0 |
| 71 | 43 | 198593, 197919 | 95 |
| 44–64 | 16–36 | 225986, 226278 | 0 |

The last workload (-2) reached a median 1.8091 Mb/s. Prefer that
range for concurrent transfers pending further characterization. No
hard cap was applied. This is an observed transition for these bursts,
not proof of a particular over-air packet type or causal mechanism.
Run sweep.py with arguments sweep, limit, upper and cap separately
starting in mode 0. The merge column is cumulative.

Across 49 successful HTTP 200 transfers of 1 MiB, the UDP tests
recorded 2060 completions, 2053 accepts, four expected application
rejects, two exact retries and one deliberate no-checksum discard.
No client retransmission, wire discrepancy or UDP queue drop.
Final TCP drops 1, late IRQ30 16 and queue-full 276. Shutdown requested
over SSH. The larger packet throughput regression remains open.
