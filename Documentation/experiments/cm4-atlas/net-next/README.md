# CM4 network data path, experimental kernel ABI

Isolated physical RAM image `001dd79a0bc065bf663c25cb306f80af043fe7f8b28888935c3ed0ee5a443a43`.
Use the private [net-stack](../net-stack/README.md) snapshot. Apply
kernel.patch there, replace net/pan/rpc.inc and run `python "$LAB/bnep.py"`
to generate the instrumented BTstack source inside the private tree.
Never edit build-pan-src. Run `bash "$LAB/worker.sh"`, embed.py and a
clean ARM build. Use this dual.py with the same replay fixtures and
combined.py with the included bench.py, prior perf.py and udp_clients.py.

```
BTstack channel/filters (ARM9) -> selected BNEP frames -> 144-byte RPC pieces
  -> CM4 Ethernet, ARP, DHCP/ACD, IPv4, DNS resolver, TCP or UDP
  <- CM4 BNEP encoding <- complete frames queued through ARM9 filters and ACL
USR -> SYS_CM4_SOCKET -> PID-owned slot -> controller client -> result
```

* Frame limit 591 bytes including up to 15 bytes BNEP. IP MTU 576.
  The caller labels first/intermediate and last chunks with offsets.
  The controller has four outbound frames and ARM9 eight inbound.
  The controller receives a fresh random seed per service request.
  The clock and DHCP data share mailbox words at different phases.
* The CM4 starts DHCP on channel open. ARM9 mirrors the lease, route
  and resolver. A 15-second acquisition failure or lane failure fences
  this instance and starts host DHCP. A link loss requires another boot
  to use the CM4 path again. Control, extensions, unrelated traffic,
  SSH, HTTP client streams and the original channel remain on ARM9.
* TCP MSS 96 -> 256, receive and send buffers 192 -> 1024 bytes per
  connection, active PCB limit 4 -> 7. No out-of-order queue. The linker
  bounds the 44694-byte network image including BSS below 10048000.
* SYS_CM4_SOCKET (63) takes a writable block of 36 unsigned words.
  Word 0 selects operation, 1 is assigned by the kernel, 2 is the
  network-order IPv4 address (zero selects gateway) or byte count,
  3 is the host-order port. Words 4..35 carry binary data. Submit
  1 resolve, 2 TCP connect, 3 UDP connect, 4 send, 5 receive, 6 close
  or 7 status. Poll with 0 (EAGAIN until complete). Result word 0:
  0 closed, 1 pending, 2 ready, 3 EOF, 4 error. A ready receive with
  count zero has no bytes yet. One endpoint per PID, two owners plus a
  separate resolver for network services. Process exit queues cleanup.
  This is a nonblocking experimental interface, not a POSIX descriptor.
* `bt resolve example.com`, `bt tcp 8080` (HTTP HEAD) and `bt udp 53`
  (DNS A question) are user-mode syscall clients. UDP ports 43000–43001 and TCP ports 43002–43065
  are reserved for clients and UDP 44000–47999 for DNS replies.
  UDP client receive holds one datagram of up to 128 bytes.

Visible Unicorn exercised the four BNEP formats, synthetic OFFER/ACK,
address conflict detection timers, DNS reply, UDP client, 256-byte TCP
echo and forced retransmission, ICMP and prior lane and HCI regressions.
The fixture injects the CM4 lane directly for the new operations.

## Physical bring-up and corrections

The first image `08e5b6ed1988a151533ae94dc095b38de1d9d196cc158cea21e22815558a2788`
obtained 10.42.77.207 with CM4 DHCP (no host fallback). The resolver,
CM4 TCP HEAD and UDP DNS probes succeeded. The first concurrent local
DNS and ICMP probes timed out, then passed twice on the warm path.
With the original lwIP single-packet ARP setting, injecting DNS plus
two echo requests before the gateway ARP reply released only the last
echo in Unicorn. With a four-entry per-neighbor queue, all three were
released in order. This is a reproduced mechanism, not a radio trace.

The first three simultaneous non-PTY SSH execs returned one exit 255.
Three pipes per exec exceed the eight-pipe kernel pool. parallel.py
uses a PTY for one of the clients. That run succeeded but recorded five
queue-full events. The second revision increases the priority FIFO
from five to eight, rotates TCP source ports to avoid recently closed
tuples, and enables the bounded ARP queue. Keep the preliminary tests
separate from the corrected image.

## Corrected VITA IV run

Bluetooth ready after 247 ms. The initial probe before DHCP missed.
The first SSH snapshot showed 10.42.77.207, gateway 10.42.77.1,
five inputs and seven outputs on the new path, fallback flag zero.
The initial three DNS, three ICMP, 1332 TCP echo bytes and process
resolution of example.com all passed concurrently. The kernel-side
resolver then completed a ping to example.com (33 ms). The applets
verified a local HTTP 200 status and a DNS response over their own
CM4 TCP and UDP endpoints.

| Simultaneous workload | HTTP B/s | Mb/s |
|---|---:|---:|
| 1 MiB HTTP only | 227753 | 1.8220 |
| Two mixed TCP streams, four UDP sessions, DNS, ICMP | 206901 | 1.6552 |
| Two short TCP streams, four UDP sessions, DNS, ICMP | 225112 | 1.8009 |
| Short streams plus both process sockets, DNS, ICMP and four UDP sessions | 219000 | 1.7520 |

One complete 1 MiB HTTP 200 per row. The rates are individual ARM9
HTTP transfers over PAN, not CM4 TCP throughput or sustained medians.
The final concurrent test returned a complete stats payload with SSH
exit 255. The next SSH command and both subsequent stats reads exited
zero. The cause of the exit status is unknown. An invalid DNS name
returned EIO, followed by three successful TCP and UDP client pairs and
resolution of example.org. A separate four-connection trial verified
16384 bytes byte-for-byte with eight DNS and eight ICMP exchanges.
Final counters were 455 inputs, 303 encoded outputs, 144 diagnostic
UDP operations, zero lane drops, fallback zero, no queue-full events,
no late IRQ30 and no host TCP drops. These counters do not measure
all internal CM4 stack losses. Shutdown requested over SSH.

Run `bash lab/cm4-atlas/net-next/build.sh` in the worktree for a
fresh build from the private baseline (optional new `cm4-...` directory
name as argument). It verifies both the baseline and result hashes.
The clean rebuild matched the tested RAM image. Run combined.py,
parallel.py, recovery.py and bulk.py from mode 0, in that order.
The application and TCP clients target the local Arch NAP. Keep this
opt-in until a lease renewal, reconnection, out-of-order traffic, resource
exhaustion and prolonged concurrent use have also been exercised.

The checked-in harness raises on nonzero SSH exit and failed worker jobs;
the measurement harness printed these failures and continued gathering counters.
