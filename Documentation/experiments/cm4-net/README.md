# CM4 network processor: coexistence experiment

**Decision:** keep the live PAN stack on ARM9. The firmware has an interesting
pre-sleep callback and real lwIP works there in an augmented emulator. The
current evidence does not establish spare RAM, bounded radio latency or a
throughput win. A board experiment should start with a counter, not TCP.

## Reproduce (offline, no USB or network listeners)

From the root, with Clang/LLD, llvm-objcopy, llvm-nm, llvm-size, Make and uv:

```sh
# The two lwIP targets need the pinned sources from make pan-deps.
# Skip this preparation if build-pan-src/lwip already has the pinned checkout.
make pan-deps
make -C lab/cm4-net check check-stack check-small ROM=/absolute/path/to/cm4-rom-28a549e6.bin
```

`check` alone needs no lwIP sources. `replay.py` checks SHA-256 of the local
32 KiB ROM and `~/Documentos/vita/firmware/bluetooth/{iram,psram}.bin`.
The tests never write the images. Controller code and dumps are not in Git.
For the comparison, lwIP was at `77dcd25a72509eb83f72b033d219b1d40cd8eb95`.
Outputs are under `build/cm4-net/`. There is no board target.

## What runs

1. A Cortex-M4 Unicorn machine runs the local controller from the reset
   vector. Peripheral registers are memory with three injected completion
   bits. Boot publishes `17.47.4` at `0x50000322`. A stock control run
   checks the H4 responses to Read Local Version Information and Read Buffer
   Size, including a second version query.
2. A separate run changes **one pointer in simulated RAM**, IRAM `0x0a04`
   (expected `0x10027139`), before reset. `0x1000ffaa` selects this slot on
   the observed path. `idle.S` calls a worker only in unmasked thread mode
   and chains to the stock routine with the original SP and return address.
   At `0x10027138` PRIMASK was 0. By `0x10027150` it was 1, including the
   other slot `0x0b2c` and WFI at `0x37a2`. Do not run network work there.
   The observed callback need not run regularly under load.
3. A separate ARM9 Unicorn machine runs compiled `host.c`. Both machines
   share one coherent test page. `0x11000000` (extension) and `0x11080000`
   (page) are **invented emulator addresses**, outside the board mapping.
   The harness advances the two CPUs serially, resumes the controller after
   WFI, and calls ROM IRQ vectors 9 and 8 for command and completion events.
   It reserves frame space and restores CPU context itself. It does not model
   exception entry, cache coherence, timing, NVIC arbitration, RF or DMA.
4. `check` translates BNEP data headers in place (all four address forms,
   both directions, three lengths). A synthetic HCI command interrupts each
   translation. The test checks the actual controller replies, original
   callback, WFI, backpressure, cancellation, late completion, invalid offsets
   and malformed packets. BNEP control and extensions return to the host.
5. `check-stack` and `check-small` run one lwIP raw listener on the M4.
   A Python peer supplies BNEP SDUs and verifies replies. The ARM9 RPCs
   `NET_IN` and `NET_OUT` stand in for **the missing live L2CAP data path**.
   `READ`/`WRITE` expose application data. Both profiles exercised ARP,
   SYN/SYN-ACK/ACK, 1,025 bytes in, 1,030 bytes out across segments, checksum
   rejection, duplicate suppression, and FIN. HCI commands were injected at
   `tcp_input` twice and `tcp_write` once per profile. The HCI and TCP flows
   are interleaved, not connected over a Bluetooth link. `TICK` advances a
   synthetic clock by 100 ms; the fixture uses static IPv4 and deterministic
   test randomness. Neither DHCP acquisition nor DNS resolution was tested.

## Comparison on this checkout

| CM4 build | text | data | BSS | total bytes | observed callback stack delta |
|---|---:|---:|---:|---:|---:|
| BNEP only | 532 | 0 | 0 | 532 | 104 |
| PiOS lwIP options | 25,486 | 10 | 113,240 | 138,736 | 436 |
| Compact lwIP | 16,718 | 8 | 15,560 | 32,286 | 428 |

`llvm-size` totals exclude alignment, the IPC page and stack. Stack deltas
sample the worker, excluding IRQ context; they are not worst-case bounds.
The compact profile has one TCP PCB, a 2,920-byte window, four pool buffers,
8 KiB heap, no out-of-order queue, UDP, DHCP or DNS. It is not equivalent
to PiOS with a 65,535-byte window and several SSH sessions. Even a raw
2,920-byte window limits one flow to about 143 KiB/s at a hypothetical
20 ms RTT before overhead. This is a calculation, not a radio measurement.

The ARM9 board code maps `0x3c000` bytes for a `0x326c8`-byte stock image.
The difference (39,224 bytes) is **not an allocation**. The controller
writes `0x10037000` to `0x301003ec` during boot (`0x1000b400`), and a
literal at `0x1000e134` contains `0x10036fac`. The latter is only 18,660
bytes after the image. Runtime structures, firmware logs and DMA need
ownership checks. The stock scatter clear `0x37d4 + 0x1004` ends at the
initial stack top `0x47d8`; that IRAM cannot simply host the prior benchmarks.

For a compressed RX frame, observed ARM9 instruction hooks with `-Oz`:

| Payload | Same translator locally | Submit with byte copy + collect | Already staged, reserve + submit + collect |
|---|---:|---:|---:|
| 28 | 254 | 440 | 202 |
| 1,500 | 254 | 12,216 | 202 |

The baseline is the same C header translator compiled for ARM9, not BTstack.
Counts exclude packet creation, CM4 work, waits, cache maintenance and
scheduling. Staging assumes a producer already writes the slot directly.
The compact TCP path reached 13,026 instruction hooks in one callback versus
287 for headers. These counts are neither hardware cycles nor latency bounds.

## Integration gates for comparing branches

- Preserve one owner of HCI, ACL credits and L2CAP sequencing. Do not run
  two consumers of `drivers/bluetooth/mailbox.h`. Retain pairing, discovery,
  BNEP negotiation, filters and channel teardown on ARM9 first. Real offload
  would require reassembly directly into owned slots or a controller-side
  data handoff; copying an SDU to the M4 and back just for headers loses.
- Before hardware: prove a region reserved across controller reset, active
  traffic, sleep and reconnect. Define uncached mappings or explicit cache
  operations on both sides. The test barriers alone cannot do this. Use
  generation-tagged descriptors, explicit buffer loans, per-flow credits,
  cancellation and reset fencing. A timed-out write may already have reached
  TCP; never blindly repeat it. A live TCP PCB cannot fall back midstream.
- First board milestone: measure pre-sleep callback cadence and stack margin
  with a minimal counter and no packets, then test short bounded work.
  USB recovery should restore the normal image. Avoid busy-waiting or
  borrowing either HCI interrupt for a second purpose. Timer progress and
  wake-up latency under real traffic are unresolved.
- For TCP migration, replace `tcp_recv`, `tcp_write`, `tcp_recved` and
  connection lifecycle callbacks in `net/ssh/server.c` with a byte-stream
  adapter. Preserve receive credit until ARM9 consumes bytes. Keep SSH,
  credentials, crypto, filesystem and rendering on ARM9. The fixture's
  single-client RPC lacks connection IDs, full close semantics and recovery.
- Compare the original PAN image, an ARM9-only in-place implementation and
  the split path, with the same AP, TCP window, workload and payload. Record
  idle and graphics throughput, latency percentiles, missed HCI completions,
  disconnect reasons, drops and reconnection. Require an end-to-end gain
  without a radio regression before changing PiOS. No evidence here
  attributes the earlier hardware HCI 0x08 to the ARM9 or fixes it.

## Physical counter trial — 2026-12-21

The counter alone ran on a VITA IV alongside the stock controller. The ARM9
lab image (SHA-256 `3f1cc8d37edfca1eab4681671bfa40984bcef8edaac0610933ce0480840dd4cd`)
was a temporary build from the working PAN tree, not this branch's base.
PAN, lwIP and SSH still ran on ARM9. No virtual extension RAM was used.

`make -C lab/cm4-net ../../build/cm4-net/counter.bin` reproduces the 54-byte
blob. `counter.instrument` verifies all three inputs and returns RAM copies.
The first halfword is alignment padding. Repacking the version publisher
at 0x1000ccce leaves space for a stackless probe at 0x1000ccec. Slot 0xa04
points to the probe, which tail-branches to 0x10027138. The temporary ARM9
driver copied the version string, zeroed the aligned word at shared +0x324,
then cleared ready at +0x320. Only then does the probe reuse four version
bytes as a counter. `bt regs` sampled the ARM9 alias 0x30100324. This requires
the matching host changes; no later consumer may depend on those version
bytes. A [standalone physical test](../cm4-atlas/physical.md) distinguished
+324 from +724 in both write orders. Live H4 traffic was not tested; see the
[1 KiB mirror hypothesis](../cm4-atlas/README.md#document-audit-shared-memory-sleep-and-alternate-layouts)
before interpreting deltas as exact invocation counts. The normal loader does not use this patch.

Bluetooth ready took 247 ms. The operator selected the saved Arch peer
after boot targeted the offline Redmi. Arch DHCP assigned 10.42.77.207.
An initial ephemeral HTTP endpoint failed (TCP -13). The following samples
all used the existing Arch server at 192.168.18.222:8080/speedtest-1m.bin,
PIO display, one HTTP 200 transfer of 1,048,576 bytes each.

| Workload | ms | KiB/s | Before | After |
|---|---:|---:|---:|---:|
| Terminal | 4594 | 222.8 | 1014723 | 1037347 |
| Torus | 19057 | 53.7 | 1141887 | 1207431 |
| Breakout Auto | 17770 | 57.6 | 1299721 | 1349188 |

Both graphical PIDs survived their respective transfers. SSH samples bracket
each download and include other activity; they do not measure spare cycles
or the longest callback gap. After the Breakout sample, the kill request
timed out and the controller logged disconnect reason 0x08. PAN and SSH
recovered automatically; the next counter read was 1489295 and the game
was gone. This demonstrates coexistence for a counter, not stability or
a speedup. There was no paired uninstrumented control. Next measure
inter-callback gaps and bounded work costs before considering packet RPC.
