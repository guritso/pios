# Why the two CPUs use a mailbox lane

A confirmed address mapping is not a cache-coherence protocol. Early
trials compared three ways of sending one request from ARM9 to a worker
beside the stock M4 controller. Each used a monotonically increasing
request ID and a separate completed ID. These VITA IV trials timed the
*host's observation* of completion, not the M4 alone.

| Physical test, December 21 | Operation and result | Consequence |
| --- | --- | --- |
| [pSRAM request and reply](../rpc-v1/psram.csv) | Separate cache lines for request, data and completion; 32 echo/sum requests verified. Request 33 exceeded the 500 ms deadline; highest previously observed completion age 222 ms. | The lane was disabled. The run did not establish whether cache visibility, which direction, or scheduling caused the failure. Later GETs do not imply continued RPC. |
| [Borrow the idle H4 TX slot](../rpc-v1/slot.csv) | 1,024/1,024 echo/sum results; peak observation age 18 ms. | Practical for diagnostics but it locked H4 TX and temporarily disabled RX tagging while a request was outstanding. |
| [Dedicated 128-byte lane](speed.csv) | 8,192/8,192 (4,096 echo, 4,096 sums); no timeout or result error. Peak 38 ms; 400 submissions happened while HCI TX was busy. | With separate space, HCI and RPC could progress without a second HCI owner or an extra doorbell. Synthetic low-rate jobs are not bulk socket throughput. |
| [First real operation: ICMP](../rpc-icmp/speed.csv) | Twelve M4 request headers completed: six compared on ARM9 and six transmitted directly. All 18 handset-to-gateway pings (including six local) returned. | Only the echo header moved, not IP routing or receive acceptance. Subsequent HTTP samples were not simultaneous with these pings. |

The original dedicated-lane test capped H4 at 320 bytes (including type)
and placed its 128-byte RPC block at `0x30100560`. It completed nine
1 MiB LAN GETs, with medians of 228,000 B/s local and 226,817 B/s
assisted. A single sequence of three GETs per mode cannot show a
throughput advantage or guarantee.

## Interface retained in PiOS

The current [H4 sender](../../../../net/pan/pan.c) caps a transfer at
**284 bytes including type**. The stock RX buffer remains 500 bytes.
The now **192-byte lane** begins at `0x30100520` with guard words
at `0x3010051c` and `0x301005e0`. ARM9 and M4 refer to [a fixed
layout](../../../../net/cm4/lane.h), not cross-CPU pointers into a
general heap. One request is in flight; its owner publishes input
before the ID, and the M4 publishes the result before the completion
ID. The worker tests for unmasked thread context and then chains back
to the stock pre-sleep routine.

A stale generation cannot release a newer operation. On a lost link,
the host retires published work before reusing the lane; an unreturned
request fences it rather than lending it to the next connection. For
the complete network path and its timeouts, see [the integrated
implementation](../net-live/README.md). For the payloads that first made
RPC worthwhile, see [the endpoint experiments](../ip-wire/README.md).

In the archived CSVs `bytes_s` is the concurrent or adjacent **ARM9
HTTP** rate. It is not request latency. Where sampled, `rssi`,
`quality`, `failed` and `slots` are controller status (the latter is
the local link-supervision timeout in 0.625 ms slots), not measured RF
throughput. Host IRQ29/IRQ30 and the M4's IRQ8/IRQ9 are not
interchangeable.
