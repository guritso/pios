# UDP datagrams on the CM4

RAM image `c4b650ae665153bd05d02ae4457fc817d64d7ffc7e297328db09aed16360eb49`.
Apply wire.patch to the isolated [UDP sockets](../udp-sockets/README.md)
snapshot, replace net/pan/rpc.inc and use this worker.sh, service.S,
sockets.c, embed.py and dual.py as in that experiment. The 1208-byte
worker retains both entry points. The C compiler reports 112 bytes of
static stack for dispatch and zero for checksum. Use the previous
paired.py and perf.py with this bench.py and check.py. Run bench.py wire,
paired.py and check.py in that order on a fresh RAM boot.

```
ARM9 IPv4 raw callback -> 4-slot FIFO -> RPC 0x22 -> CM4 UDP and sessions
ARM9 raw_sendto_if_src <- checked UDP reply (24 B) <- CM4 UDP checksum
```

The raw callback consumes only traffic from the gateway to the leased
local IPv4 address on ports 42424/42425. Other traffic continues through
lwIP, including DHCP and DNS. IPv4, routing and allocation remain on
ARM9. This service supports only a 16-byte application message. The
host checks the actual byte count before copying; the controller checks
the UDP length field, ports and IPv4 pseudo-header checksum before
touching the endpoint table. The diagnostic service requires a nonzero
checksum even though IPv4 permits omission. A computed zero is sent as
ffff. The two descriptors and four sessions follow the previous protocol.

The lane input is 40 bytes at +40: source and destination IPv4 addresses,
epoch, time and a 24-byte UDP datagram in wire order. UDP completion
uses status at +100 (0 success, 1 internal error, 2 invalid datagram)
and the complete response at +104..127. ICMP retains its original ABI.
The host checks reversed ports, length, nonzero checksum, decision and
correlation fields before sending. Mode 1 independently verifies the
input checksum, builds and sends the local response using the CM4
decision and sum, and compares all six words. Mode 2 sends CM4 bytes.

bt regs reports cumulative checked/calls (w), mismatches/invalid (e)
and ticks/ticks-per-ms (t). Timer 2 brackets only ARM9 lane_build,
including comparison overhead in mode 1. It excludes queueing, waiting,
raw callbacks and IP transmission. Do not treat the difference as total
ARM9 savings over stock lwIP. The Unicorn fixture exercised both modes
against an independent big-endian checksum, six malformed inputs with
unchanged state, a valid packet after rejection and a generated zero
checksum, plus the previous session, ICMP and RX scenarios.

## Physical VITA IV, 2026-12-21

Bluetooth ready in 247 ms. Two of seven startup probes returned. After a
host parser error and an incorrectly resumed mode, excluded the six
preliminary GETs and restarted the full sequence in mode 0 without
rebooting. UDP counters were still zero. The complete run returned
120/120 host probes and 18/18 outgoing PiOS pings. [Nine 1 MiB GETs](speed.csv)
returned HTTP 200: median 1.8232 Mb/s local without UDP, 1.8032 in
compare and 1.8040 assisted with bursts of four concurrent sessions.

[Eight more HTTP 200 GETs](paired.csv), assisted ABBA ABBA order:

| Workload | Median B/s | KiB/s | Mb/s |
|---|---:|---:|---:|
| HTTP | 227902.5 | 222.56 | 1.8232 |
| HTTP plus four UDP sessions | 224967.5 | 219.69 | 1.7997 |

The loaded median was 1.29% lower. These four samples per workload
include the cost of additional radio traffic. All 520 expected UDP
replies matched with zero client retransmissions (514 accepts, four
application rejects, two deliberate repeats). The ARM9 compared 164
replies byte-for-byte; 356 were sent directly from controller output.
At 25985 ticks/ms, lane_build used 47300 ticks over the 164 comparison
calls (11.10 us/call) and 53896 ticks over 356 assisted calls (5.83 us).
The comparison includes redundant work; this is not a CPU speedup
measurement against the previous firmware.

The separate check.py opened a session, sent an add of 91 with Linux
SO_NO_CHECK and got no reply. The invalid count rose by one. An add
of 5 with the same sequence and normal UDP checksum returned 5, as did
close. Final 524 UDP completions: 523 replies and one intentional
discard. Zero wire differences, queue drops, TCP drops, TX errors and
late IRQ30 completions. Shutdown requested via SSH.
