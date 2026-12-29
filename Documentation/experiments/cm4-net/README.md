# Can PiOS run code beside the stock Bluetooth controller?

The first two-CPU experiment established a place to run small work
without taking HCI ownership from the ARM9. It did **not** migrate
production TCP to the M4. The [current PAN implementation](../cm4-atlas/net-live/README.md)
now uses a different, physically tested memory window and transport.

## What the model proved

Unicorn ran the stock 17.47.4 controller from reset to its sleep
instruction. A hook at the pre-sleep callback ran only in unmasked
thread mode and chained to the stock routine. A second emulated CPU
ran an ARM9 caller. A coherent test page at `0x11080000` and worker
at `0x11000000` were **invented model addresses**, not board memory.

The BNEP header translator handled all four address forms while the
stock controller still answered HCI queries. Separate lwIP fixtures
brought up ARP and one TCP listener on a static IPv4 address; they
checked 1,025 bytes in, 1,030 bytes out, checksums, duplicate suppression
and FIN. The Python peer supplied frames directly. HCI and TCP were
interleaved, not connected over a real Bluetooth link. The harness
advanced each CPU serially and supplied completion bits, interrupts
and time; it did not model RF, DMA, cache visibility or NVIC timing.

| Historical M4 profile | Text + data + BSS (bytes) | Observed worker stack delta (bytes) |
| --- | ---: | ---: |
| BNEP only | 532 + 0 + 0 | 104 |
| Original PiOS lwIP options | 25,486 + 10 + 113,240 | 436 |
| Compact one-connection TCP | 16,718 + 8 + 15,560 | 428 |

These totals exclude alignment, IPC and stack; the deltas exclude IRQ
context and are not worst-case bounds. The compact profile had an 8 KiB
heap, a 2,920-byte TCP window, four pool buffers and **no UDP, DHCP or
DNS**. It is not the profile in today's PAN build.

For a 1,500-byte payload, the same header transform used 254 ARM9
instruction hooks locally versus 12,216 with byte-copy submission;
a producer writing directly to the slot needed 202. At 28 bytes the
three counts were 254, 440 and 202. These are model instruction counts,
not cycles. Copying a frame just to move its header calculation was
not a useful reason to split the stack.

## Physical counter trial (December 21, 2026)

A temporary RAM image added only a counter to the callback. ARM9 still
ran all PAN, lwIP and SSH work. The test transferred the same 1 MiB LAN
HTTP object to the VITA once per workload, using PIO display output.

| Foreground workload | HTTP ms | KiB/s | Sampled counter before → after |
| --- | ---: | ---: | --- |
| Terminal | 4,594 | 222.8 | 1,014,723 → 1,037,347 |
| Torus | 19,057 | 53.7 | 1,141,887 → 1,207,431 |
| Breakout Auto | 17,770 | 57.6 | 1,299,721 → 1,349,188 |

Both games survived their respective transfer. The board therefore ran
the counter alongside real radio traffic. The samples also include SSH
and other work: they do not give callback deadlines or spare cycles.
There was no uninstrumented control, and an HCI `0x08` disconnect after
the Breakout sample recovered automatically. No cause or stability gain
was established. Temporary ARM9 image SHA-256:
`3f1cc8d37edfca1eab4681671bfa40984bcef8edaac0610933ce0480840dd4cd`.

For checks available from this tree, see [replay prerequisites and
limits](../cm4-atlas/README.md#verification-from-this-checkout). The
early full/compact stack research builds themselves are not published.
