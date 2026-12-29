# From one UDP session to a compact IPv4 stack

These were different RAM images, not features all added to the production
network interface at once. **Where a packet enters the M4 determines
what a test proves.** In particular, an M4 application producing a reply
is not the same as the M4 owning the UDP/IP stack. See [the integrated
split](../net-live/README.md) for what PiOS runs today.

## Moving the protocol boundary

The following physical experiments used an Arch Bluetooth NAP and an
ARM9 LAN HTTP download. Each paired series alternated HTTP alone versus
HTTP with additional UDP work in ABBA ABBA order (four GETs per group).
Rates are median delivered HTTP bytes/s. They include contention from
extra packets on the link; they do not isolate the cost of M4 execution.

| What moved onto the M4 | Per-run data | HTTP alone / with UDP (B/s) |
| --- | --- | ---: |
| A single session's ordering, exact-retry check and running sum. ARM9 still owned the UDP PCB and wire headers. | [Main](../rpc-udp/speed.csv) · [paired](../rpc-udp/paired.csv) | 227,851.5 / 226,304 |
| Two diagnostic endpoints, each holding two sessions. Two ARM9 UDP PCBs and a four-entry FIFO still transported the messages. | [Main](../udp-sockets/speed.csv) · [paired](../udp-sockets/paired.csv) | 227,037.5 / 226,132 |
| Whole UDP datagrams for the gateway-only service on ports 42424/42425. The M4 validated UDP and generated its reply; IPv4 and routing remained on ARM9. | [Main](../udp-wire/speed.csv) · [paired](../udp-wire/paired.csv) | 227,902.5 / 224,967.5 |
| A complete IPv4/UDP response for variable-size requests. ARM9 still selected packets *after* its own IPv4 input checks and transmitted the result. | [Main](speed.csv) · [paired](paired.csv) | 228,099.5 / 208,216 |

In the single-session trial, 436 UDP operations and 12 ICMP headers
completed. The four-session test returned all 520 expected replies
without a client retransmission, including intentional rejects/repeats;
its final counters also recorded one TCP drop. The separate whole-UDP
trial compared 164 replies byte-for-byte and transmitted 356 directly.
A deliberate no-checksum datagram received no reply and did not advance
the session. IPv4 normally permits an omitted UDP checksum; this was the
stricter policy of the diagnostic service. None of these endpoints was
a general-purpose POSIX socket.

## A reproducible size boundary, not an RF explanation

The first IPv4 worker accepted **44–80 byte IP packets**, a 16-byte
command plus 0–36 extra UDP payload bytes. In the [first size
sweep](sweep.csv), spacing requests by 12 ms did not restore the HTTP
baseline. The [lower](limit.csv) and [upper](upper.csv) sweeps narrowed
the transition. [Boundary trials](cap.csv) then tested adjacent sizes
in both orders:

| IP reply bytes | UDP payload bytes | HTTP B/s (two runs) | New TCP ACK replacements per run |
| ---: | ---: | --- | ---: |
| 69 | 41 | 226,327; 226,181 | 0 |
| 70 | 42 | 227,210; 224,678 | 0 |
| 71 | 43 | 198,593; 197,919 | 95 |

Here `extra` is the suffix after the 16-byte command. In the sweep files
`-1` denotes the variable-length workload and `-2` the narrower 44–64
byte IP range; `merge` is a **cumulative** host TCP ACK-replacement
counter, not loss. Across the series, 49 one-MiB HTTP 200 responses
completed and no UDP wire comparison differed. One TCP drop, 276 queue-full
events and 16 late TX completions had already accumulated by the first
stats sample of the later sweep; they cannot be assigned to its size cases.

A [wider lane and asymmetric response test](../ip-wide/wide.csv) allowed
44–144 byte IP packets and could acknowledge a large request with a
44-byte reply. Under the recorded workload, replacement counts increased
with **full 71- and 144-byte replies**, not 70-byte replies or the compact
acknowledgements. The completed repeat checked 600 exchanges and ten
GETs. However, two HTTP-only controls on that boot achieved only 76,354
and 76,543 B/s; it did not reproduce the previous isolated rate. These
results identify an observed response-size boundary, **not** a Bluetooth
packet type, a universal MTU or the cause of the HTTP difference.

## Bringing up real lwIP on the controller

A later compact-stack image put real TCP and UDP PCBs on the M4, not
just the application replies. An ARM9 raw callback selected traffic
from the gateway. The controller serviced a TCP echo on 42426 (96-byte
MSS), one DNS A record on 42427 and tagged ICMP. The ARM9 still handled
DHCP, routing, SSH and normal HTTP. On the handset, two simultaneous
echo connections returned **1,332 bytes checked byte-for-byte** in the
initial test. A one-MiB ARM9 HTTP transfer measured 228,249 B/s alone,
173,461 with mixed TCP writes/DNS/ICMP/four UDP sessions, and 223,291
or 222,391 with the lighter short-message workloads. Forced TCP
retransmission at this milestone was tested in Unicorn only.

The next revision fed selected **BNEP frames** to M4 Ethernet/ARP, ACD,
DHCP and DNS, added process-owned clients, and raised TCP MSS to 256.
On the corrected handset image the M4 acquired a lease with no ARM9
fallback. A process TCP client received an HTTP 200 status; a UDP client
received a DNS answer. Four concurrent echo connections verified 16,384
bytes. One 1 MiB ARM9 HTTP download per workload measured **227,753 B/s**
alone, **206,901** with mixed clients, **225,112** with short clients
and **219,000** with the short workload plus both process sockets. These
are individual ARM9 downloads, not results from the four M4 streams.

The early revision lost eligible packets during cold gateway ARP in a
replay. A four-packet per-neighbor queue released the waiting DNS and
two ICMP packets in order in that model; the corrected physical image
also passed the initial concurrent test. This explains the queue choice,
not a claim to have traced a particular over-air loss. See [the integrated
control and reconnect tests](../net-live/README.md) for later evidence.
