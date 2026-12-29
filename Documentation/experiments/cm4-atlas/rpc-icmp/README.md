# ICMP echo requests through the dedicated RPC lane

RAM image `75e6eeacc0f63aba91fcb301ff6a450acd935a905ceeecb46638f55c8fb2b369`.
Apply icmp.patch to the [dedicated lane](../rpc-lane/README.md) snapshot
and replace net/pan/rpc.inc with this directory's file. Follow the lane
build and isolated loader steps using this service.S, embed.py and dual.py.
The 328-byte combined worker keeps both entry points. Use bench.py with
the previous perf.py and `python -Bu bench.py icmp` from the lab build.

```
PiOS ping -> DNS/target, sequence, random tag (ARM9)
          -> op 0x13, size 8, sequence + tag -> CM4
          <- type 8, code 0, ICMP checksum  <- CM4
          -> raw_sendto / IPv4 / BNEP -> gateway
          <- verify address, length, checksum, sequence and tag (ARM9)
```

This replaces the synthetic job generator. Only outgoing PiOS echo
requests use the new opcode. Inbound host probes use the existing stack.
The controller builds the first four bytes of a 12-byte Echo Request.
The two opaque 32-bit words follow unchanged in the packet. Folding
little-endian halfwords produces the checksum in memory byte order.
The type and code are checked on return. The host sends a locally
constructed header in local and comparison modes. In assisted mode it
copies the controller result directly, without a second checksum pass.
The mode is captured at submission. No pbuf is held while waiting.

One job at a time. A 100 ms deadline, guard failure or malformed response
disables further RPC until reboot and selects the local path. Losing the
ticket or network cancels a pending request and disables slot reuse.
`stop` includes cancellation. `ms` is cumulative time from submission
to successful observation in scheduler milliseconds, `peak` the maximum.
The ping RTT starts after header construction. These are not CPU cycles.

Visible dual Unicorn ran 112 headers (including all-ones input), checked
checksums independently in network order, rejected concurrent requests,
exercised timeout over timer wrap, cancellation, corrupt guard, invalid
length and late replies. It also tested the H4 send limit, 24 BNEP/IP
prefix cases and 13 linked receive scenarios. The RPC fixture invokes
the ARM9 submission and completion routines and the CM4 pre-sleep hook;
it does not simulate routing or a gateway.

## Physical VITA IV, 2026-12-21

Bluetooth ready after 247 ms. Seven startup probes missed before SSH.
After startup, 120/120 host probes and 18/18 outgoing PiOS pings to
10.42.77.1 returned. [Nine HTTP 200 downloads](speed.csv), each 1 MiB.
Rates are medians of three integer B/s samples. The pings preceded the
downloads in each group, so these are not concurrent ICMP workloads.

| Mode | Gateway RTT samples (ms) | CM4 headers | KiB/s | Mb/s |
|---|---|---:|---:|---:|
| Local | 13,8,20,13,8,16 | 0 | 220.88 | 1.8094 |
| Compare | 11,12,12,8,11,15 | 6 checked | 223.68 | 1.8324 |
| Assisted | 7,7,12,15,12,8 | 6 sent directly | 222.03 | 1.8189 |

All 12 RPCs completed. No comparison differences, stops or errors.
Observation time totaled two scheduler milliseconds with a peak of one;
zero ticks does not imply zero latency. No CPU savings inferred. The
RX path counted 2473 TCP comparisons and 2469 assisted calls, no stale
tags, mismatches or bad checksums. One queue-full event, no TX errors,
TCP drops or late IRQ30 completions. Shutdown requested via SSH.
