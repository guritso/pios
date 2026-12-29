# RX link v1: slot freshness and BNEP/IPv4 header reuse

VITA IV diagnostic ARM9 `84dfb642d7a5178c7fb2b3e53a6bd49750d35fce6aa4ece786fe55ba59032106`.
Build on the [expanded RX lab](../exec-rx/README.md). Apply `link.patch`
to that snapshot, use its rx.S, publish.bin and instrument.py, and
this directory's worker.S, embed.py and dual.py. The 180-byte worker
is loaded at CM4 1003c000. Rebuild the ARM9 image from scratch after
embedding the new code. Use only the isolated RAM loader.

## Shared fields after consuming the firmware version

All offsets relative to ARM9 30100000 / CM4 50000000, little endian.
The single stock RX slot is also the lifetime of one metadata reply.

| Offset | Producer | Encoding |
|---|---|---|
| 329 | ARM9 | 0 disabled; bit 7 selects v1, bits 0–6 rolling sequence |
| 328 | CM4 | echo of the token sampled on entry to the extended worker |
| 324 | CM4 | unfolded 32-bit sum of the entire H4 slot |
| 322 | CM4 | bits 0–8 length, 9–11 class, 12–15 layout |

Classes follow the expanded RX experiment. Layout 0 means no recognized
header, 1/2/3 mean IPv4 at byte 12/18/24 in the H4 start. The controller
publishes before the ordinary RX notification, with DMB. ARM9 checks
echo, token, tag shape and length, copies metadata, clears tag and echo,
and advances the token before releasing the same slot. Mode changes
also rotate the token. A missing or stale result forces local checksum
calculation, never another wait. The sequence wraps every 128 advances;
it is a freshness check within single-slot ownership, not a general
replay defense or a reset-safe multi-request channel.

Only a valid TCP-class prefix at the beginning of a slot can supply the
offset. The parser retains it across subsequent chunks of that H4 record,
not across records. The ARM9 confirms the BNEP encoding and length bounds.
A valid 20-byte IPv4 header sums to 65535, so it can be omitted from the
prefix subtraction modulo 65535. Unrecognized prefixes still use local
parsing. lwIP continues to verify the IP header. BTstack retains BNEP
control and reassembly; this is not a socket RPC implementation.

`bt regs` snapshots and cycles local, compare and assisted. `hint` counts
uses of the verified offset path, not delivered packets. `stale` counts
token failures and `miss` malformed tags. `wraps` includes mode changes.
Unicorn tested 24 prefix combinations and 13 linked receive scenarios
including stale echo with a poisoned sum, sequence rollover, absent
metadata, split records, bad TCP checksums and changed IP identity.

## Physical VITA IV, 2026-12-21

RAM boot, Bluetooth ready after 247 ms. Four of five startup pings
returned. [Three groups](speed.csv) using the speed-ab protocol:
40/40 measured replies and three HTTP 200 GETs of 1 MiB in each group.
The medians use integer bytes/s, not rounded display values.

| Mode | TCP calls | Offset uses | Median KiB/s | Mb/s |
|---|---:|---:|---:|---:|
| Local | 2377 | 0 | 223.09 | 1.8276 |
| Compare | 2339 | 2339 | 222.75 | 1.8248 |
| Assisted | 2334 | 2334 | 222.95 | 1.8264 |

The first interval includes startup. No comparison differences, bad IP
or TCP sums, malformed tags or stale echoes. 159 sequence wraps observed.
No increase in local calls during enabled intervals. Final stats showed
zero full queues, TX errors, TCP drops and late TX completions. No timing
claim for prefix reuse alone. Stale replies were injected in emulation
only. Shutdown requested over SSH.
