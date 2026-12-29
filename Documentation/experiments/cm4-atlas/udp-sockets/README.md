# CM4 UDP endpoints and four live application sessions

RAM `ff55362147df262b873f8c06adf8df58fbc5bc797680707425b33e803b290cd1`.
Start with the [stateful UDP lab](../rpc-udp/README.md). Apply sockets.patch
to that snapshot, replace net/pan/rpc.inc, run `bash "$LAB/worker.sh"`
from the isolated build tree, then `python "$LAB/embed.py"` and a clean
ARM build. Keep the previous isolated loader, instrument.py and RX hook.
Use this dual.py, bench.py and paired.py with the previous perf.py.

```
Arch two UDP source ports x VITA 42424 and 42425
    -> ARM9 lwIP, two PCBs, four-entry FIFO including the active request
    -> single-flight 0x21 lane -> CM4 socket table at 1003d000
    <- checked route, nonce, sequence, verdict and sum <- CM4
    <- ARM9 udp_sendto from the matching local port
```

The 1012-byte combined worker links freestanding Thumb C into the
pre-sleep callback. dispatch uses 64 bytes of compiler-reported stack
plus the assembly saves and alignment. The 156-byte private table holds
two generation-tagged descriptors and two sessions per descriptor.
The controller lazily creates and binds both sockets on the first
datagram, closing the old descriptors when the host link epoch changes.
No host access to this table after boot. udp_recvfrom reads one fixed
message from the lane. udp_sendto publishes a reply for the host to
transmit. These functions are internal to the CM4 application; no POSIX
syscalls, arbitrary payloads or independent controller network stack.

The little-endian 16-byte application protocol follows rpc-udp. The
session key now includes local port, IPv4 peer, source port and nonce.
A third active session on a port is rejected. A close leaves a retry
record that a later open may reclaim. It does not close the listening
descriptor. Expiry is checked lazily after 10 seconds. Host queue overflow
drops the new request; exact retries do not repeat the last addition.
Host MMIO offset +44 packs local port high and peer port low. Reply
+112 through +127 carries peer IP, ports, nonce and sequence, checked
against the queue head before sending. The host UDP PCB pool grows
from four to six. Only the configured gateway may use this lab service.

Visible dual Unicorn ran 33 UDP transitions across the linked ARM9
submission and completion functions and CM4 callback, including full
capacity, session reuse and routing. It also ran the ICMP, failure,
H4 boundary, prefix and linked RX cases. The host FIFO and lwIP routing
require physical tests. Run bench.py sockets, then paired.py in mode 0.

## Physical VITA IV, 2026-12-21

Bluetooth ready in 248 ms. Seven initial probes missed before SSH.
After startup, 120/120 measured host pings and 18/18 outgoing PiOS
pings returned. [Nine HTTP 200 GETs](speed.csv) of 1 MiB: local median
1.8248 Mb/s, compare with UDP 1.8032, assisted with UDP 1.8098.

Both enabled modes ran the four-session test. Two source ports each
sent to both destination ports with a common nonce. A third client on
the first endpoint was rejected, then admitted after a close. Repeating
the close returned the previous answer. A later add from the displaced
client was rejected. The other three sessions continued with distinct
sums. Each loaded GET ran alongside 12 bursts of four requests: open,
ten additions, close. The host FIFO reached four. The initial series
completed 340 RPCs including 12 ICMP jobs without drops.

[Eight more 1 MiB GETs](paired.csv) in assisted mode, ABBA ABBA order:

| Workload | Median B/s | KiB/s | Mb/s |
|---|---:|---:|---:|
| HTTP | 227037.5 | 221.72 | 1.8163 |
| HTTP with four UDP sessions | 226132 | 220.83 | 1.8091 |

The median was 0.40% lower under load, with four samples per group.
This does not measure CPU savings or isolate radio variation. All 520
UDP replies matched (514 accepts, four intended rejects and two exact
repeats), no client retransmissions. Final snapshot: 532/532 RPCs,
19 ms peak time to observation, zero UDP drops, stale tags or RPC errors.

One TCP checksum failure, one TCP drop and one queue-full event were
recorded by the end of the second series. No TX errors or late IRQ30.
All eight GETs and the final bt regs snapshot completed before the last
bt stats SSH command exited 255. A retry returned counters with exit
255. PAN still answered 3/3 probes; four subsequent SSH execs including
bt stats exited 0. The failure source and any relationship between these
events are unknown. Shutdown requested via SSH.
