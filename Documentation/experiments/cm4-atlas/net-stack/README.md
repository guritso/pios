# A compact lwIP instance beside the stock controller

Isolated RAM image `d6e74983dbf94a0f3e52de9f5f4d3f8d95f6abe6ac00a95306962af134c1f84f`.
Start with the [wide IP lab](../ip-wide/README.md), apply stack.patch,
replace net/pan/rpc.inc, run `bash "$LAB/worker.sh"`, embed.py and a clean
ARM build. Use this dual.py with the same replay fixtures and isolated
loader. Run bench.py with udp_clients.py and the prior perf.py from mode 0.

```
ARM9 BTstack / BNEP / IPv4 raw filter (gateway only)
    -> six queued inputs -> 0x25 lane -> CM4 ip4_input / lwIP timers
    <- checked IPv4 output <- six-frame queue <- TCP, DNS or ICMP
```

The new instance uses 17196 bytes text, 10 initialized data and 11566
BSS, with a linker bound below 10048000. The earlier UDP service moves
its state and scratch to 10048000 and 10048400. The assembly wrapper
saves the stock stack pointer and uses a descending private stack from
1004c000 for the C calls. Boot clears the extension before embedding.
The service still runs only in unmasked thread mode. Each RPC delivers
at most one packet and returns at most one, with bit 8 requesting a
drain. ARM9 sends empty timer requests at 125 ms idle intervals after
first use. In-flight timeouts fence the lane. A lost lease or changed
address fences the stack until reboot.

* TCP 42426: echo with 96-byte MSS, four PCB slots, 192-byte receive
  window, no out-of-order queue. The controller owns connection state.
* UDP 42427: exact IN A query for vita.test, TTL 5, no recursion. This
  is a one-record responder, not migration of the PiOS DNS resolver.
* ICMP echo identifier 4d34: inbound request handled by CM4 lwIP.
* UDP 42424/42425: prior four sessions, separate application path.
* ARM9 still owns DHCP, routing, the SSH server and other IP traffic.

Visible dual Unicorn ran the real CM4 callback with stock HCI commands,
bad SYN checksum, handshake, a 96-byte echo, DNS and ICMP while the TCP
ACK was withheld, timer retransmission, FIN and epoch rejection. It
also ran the previous UDP length, ICMP, prefix and linked RX checks.
The stack fixture injects the lane directly and does not model radio
timing. The physical harness tests two clients concurrently with DNS,
ICMP, four UDP sessions and an ARM9 HTTP transfer.

## VITA IV physical run

Bluetooth ready in 247 ms. Seven startup probes missed. The first
client asserted on a 96-byte partial read of a 192-byte TCP echo.
A timed Python socket can return a short read with MSG_WAITALL.
The client now collects bytes to the requested length with a deadline.
The same RAM image then passed the following tests:

| Test | TCP bytes verified across two connections | DNS | ICMP | UDP exchanges | HTTP B/s |
|---|---:|---:|---:|---:|---:|
| Initial concurrent check | 1332 | 2 | 2 | 0 | - |
| HTTP only | - | - | - | - | 228249 |
| Mixed TCP writes 1–257 bytes | 3996 | 20 | 20 | 48 | 173461 |
| Short messages A | 576 | 4 | 8 | 48 | 223291 |
| Short messages B | 576 | 4 | 8 | 48 | 222391 |

Run short.py after bench.py. Each short trial uses 24-byte TCP writes
at 300 ms intervals and fewer ICMP and DNS requests. All four downloads
were HTTP 200 with 1048576 bytes. The offered load changes, so these
are workload results, not proof of a fix for throughput under load.
The merge counter stayed at 251 during both short trials. Final
counters including the preliminary run: 441 stack inputs, 175 TCP,
52 DNS and 60 ICMP outputs, zero reported lane drops, no queue-full
events or late IRQ30. These counters do not measure internal lwIP loss.
TCP retransmission was forced only in Unicorn. Physical shutdown
requested via SSH. This is an experimental private endpoint path;
neither the ARM9 SSH transport nor its DHCP client has moved.
