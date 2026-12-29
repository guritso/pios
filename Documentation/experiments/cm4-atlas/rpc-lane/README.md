# Dedicated request/reply lane in the PAN lab TX reservation

RAM image `dfee326e2b19198cf160076d987a791e3fa4e8e4a6cac9157339fdd04e4067ec`.
Apply lane.patch to the [RX link v1](../link-v1/README.md) snapshot.
Use rpc.inc, service.S, embed.py and dual.py here and instrument.py
from [rpc-v1](../rpc-v1/README.md). As there, concatenate the link-v1
worker.S and this service.S, assemble at 1003c000, embed before the
clean build and use the isolated RAM loader only.

This lab partitions the physical 500-byte TX reservation. Addresses
are shared mailbox addresses, not controller pSRAM aliases.

```
30100400 .. 3010053f   up to 320 bytes including H4 type
30100540 .. 3010055f   gap, guard word at 3010055c
30100560 .. 301005df   RPC, 128 bytes
301005e0 .. 301005f3   gap, guard word at 301005e0
301005f4 .. 301007e7   normal 500-byte H4 RX
```

The existing PAN image limits the advertised Classic ACL data length
to 240 (245 with H4 and ACL headers); H4 commands can use 259 bytes.
The only PAN send path now rejects anything above 320 before copying.
Keep this restriction local to this diagnostic transport. This layout
is not compatible with another host writer using the full 500 bytes.
Neither the hardware stride nor the stock firmware descriptor changes.
The stock consumer must honor TX_SIZE. The host checks two boundary
words and a magic field, not every byte of padding.

The RPC protocol follows the pSRAM experiment, except for the fixed
base, magic 31435052 hex at +4, and no cache operations on this MMIO
window. The controller checks magic before accepting requests. No
H4 doorbell, TX lock, RX token suspension or dedicated IRQ. One job
at a time, alternating echo and unfolded sum, minimum spacing 6 ms,
up to 8192 requests per boot. `both` counts submissions while the
ARM9 HCI busy flag is set; it is not a measurement of radio airtime.
A bad guard or incorrect answer stops submissions, as does a 500 ms
timeout. HCI continues independently. Only synthetic RPC inputs here.

Unicorn ran the linked host sender at the 320-byte boundary, rejected
321 bytes, issued 112 requests with busy set, checked the retained
host TX bytes and injected a guard failure. It also exercised delayed
completion across timer wrap, invalid requests, stock HCI commands
and the link-v1 prefix and TCP tests. Shared fields are copied by
the harness. Physical concurrency must be checked separately.

## Physical VITA IV, 2026-12-21

RAM boot confirmed Bluetooth ready in 247 ms. Five startup probes missed
before SSH. [Nine downloads](speed.csv) with the speed-ab protocol: all
120 measured replies and nine HTTP 200 responses of 1 MiB. Cumulative
submission and completion counts were equal at each snapshot.

| Mode | Median B/s | Mb/s | Completed | Submitted while busy |
|---|---:|---:|---:|---:|
| Local, RPC idle | 228000 | 1.8240 | 0 | 0 |
| Compare, RPC active | 226915 | 1.8153 | 3511 | 182 |
| Assisted, RPC active | 226817 | 1.8145 | 7017 | 336 |

Assisted median was 0.52% below local in this boot. Only three samples
per mode; no guarantee of a minimum rate. No local TCP count increment
in either enabled interval. To reach the workload limit, re-entered
compare and ran two additional GETs (226572 and 228050 B/s) outside
the table. Final: 8192/8192, 4096 echo and 4096 sums, zero timeouts
or errors, 38 ms peak to observation, 400 submissions with HCI busy.
Largest outgoing H4 record 252 bytes, zero oversize rejections. 3861
TCP comparisons and 2338 assisted calls. No tag misses, stale echoes,
mismatches, bad checksums, late TX completions or TCP drops. Two queue
full events and no TX errors. Shutdown requested via SSH. The next
step is a real network operation through this interface; sustained
bulk data transfer and reset recovery remain untested.
