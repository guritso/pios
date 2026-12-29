# Executing an RX classifier in the expanded pSRAM window

Experimental RAM image `bf022cdde223baec18103feb5b2def46b63e5bd30c2b17f932b8382e8b592d4a`.
Use the [block lab](../fused-rx/README.md) plus `exec.patch` (not the
window scan patch). This adopts the [64 KiB mapping](../window/README.md)
and copies 156 bytes of Thumb code to ARM9 143a0000 before cache
maintenance, readback and controller release. No live code updates.

```
stock H4 RX handoff -> version trampoline -> IRAM E4: masks, size, sum
   -> CM4 1003c000: publish raw sum, classify prefix, publish tag, DMB
   -> stock 1002c574: publish RX size and signal ARM9
```

Only the expanded-window worker emits the tags. No other producer is
enabled. The packed halfword at shared +322 has length in bits 0–8
and class above: 0 no match, 1 TCP, 2 ICMP, 3 other IPv4 protocol,
4 invalid IPv4 header checksum. The classifier requires an H4 ACL
start at slot byte zero, a dynamic CID, unextended BNEP encoding
0/2/3/4, IPv4 EtherType and a complete 20-byte IHL 5 header. This is
a prefix hint: it does not validate the channel, full lengths or
fragmentation. Class 0 includes HCI events and continuations. ARM9
still owns reassembly, BNEP and IPv4 acceptance. Only the raw sum
feeds the existing TCP verification path; classification is diagnostic.

Block parsing in all modes. `bt regs` snapshots cumulative counts and
changes the next mode: 0 local, 1 compare class and raw sum per tagged
slot plus stock TCP verification, 2 use assisted TCP results with
fallback. `miss` counts missing/invalid tags when enabled. `mismatch`
covers raw sum or class disagreement. `diff` is the TCP comparison.

## Offline reproduction

In the isolated build directory, LAB points here. Use the same publish.bin
as the block lab. Build from scratch after generating worker.inc:

```sh
for n in rx worker; do
    addr=0xe4
    if [ "$n" = worker ]; then addr=0x1003c000; fi
    clang --target=arm-none-eabi -mcpu=cortex-m4 -mthumb -nostdlib -fuse-ld=lld \
      -Wl,--image-base=0,-Ttext=$addr,-e,$n "$LAB/$n.S" -o "$n.elf"
    llvm-objcopy -O binary -j .text "$n.elf" "$n.bin"
done
python "$LAB/embed.py"
TMPDIR="$PWD" make -j6 arm
uv run --no-project --with unicorn python -B "$LAB/dual.py" "$NET" "$ROM"
```

Use this lab's instrument.py in the temporary loader. NET and ROM as
in the RX lab. Unicorn verifies the embedded bytes, maps the worker
at the controller address and exercises 24 prefix cases (four encodings,
three protocols, good/bad IPv4 checksums). Eleven linked receive cases
include a bad TCP checksum, masked dispatch, stale header and mixed
records. The BTstack handoff and IRQ status are modeled as before.

## Physical VITA IV, 2026-12-21

USB confirmed base 364000, size 4c000 and Bluetooth ready in 247 ms.
Five startup pings missed before SSH. Same [speed protocol](../speed-ab/README.md):
40/40 measured replies in each mode, three HTTP 200 responses of
1,048,576 bytes per mode. [Individual transfers](speed.csv), medians
from integer bytes/s:

| Mode | KiB/s | Mb/s | TCP calls | Tagged slots | TCP / ICMP prefixes |
|---|---:|---:|---:|---:|---:|
| Local | 223.00 | 1.8268 | 2376 | 0 | 0 / 0 |
| Compare | 222.42 | 1.8220 | 2334 | 10211 | 2334 / 40 |
| Assisted | 222.56 | 1.8232 | 2334 | 10215 | 2334 / 40 |

The first interval includes startup; all include SSH. No tags were
missing while enabled. All 10211 compared class/sum pairs matched, as
did all 2334 TCP comparisons. No bad IP or TCP sums observed. No TX
errors, full queues, late IRQ30 or TCP drops in final stats. The tag
producer in extended pSRAM ran on 20426 slots with the original radio
firmware active. This establishes instruction fetch in the tested range,
not the whole 64 KiB or a writable coherent RPC region. No general
socket service, L2CAP ownership transfer or replacement IP stack here.
Shutdown requested via SSH.
