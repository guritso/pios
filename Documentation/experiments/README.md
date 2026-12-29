# Experiments and measurements

| Question | Start here |
| --- | --- |
| What actually runs on the Cortex-M4 in a PAN build? | [Integrated network path and handset validation](cm4-atlas/net-live/README.md) |
| How were the M4 memory map, packet path and RPC transport established? | [SC6531E controller atlas and datasets](cm4-atlas/README.md) |
| What did the first two-CPU model show that the handset did not? | [Controller coexistence and physical counter](cm4-net/README.md) |
| What was tested in the native shell port? | [POSIX shell experiment and import records](posix-shell/README.md) |
| Which display, emulator and file-transfer results came from which environment? | [December 19 validation](2026-12-19.md) |

The [December 18 stream sweep](bt-2026-12-18.csv) predates the PAN
measurements. It times authenticated payload **from Arch to the VITA**
over the direct Bluetooth transport, not IP or SSH. At 448 bytes per
packet, window 16, ACK every eight packets, the three 256 KiB samples
had a median of 64,217 B/s. The 129,753 B/s peak was one **64 KiB**
transfer in the window sweep, not a sustained rate.

For current network setup use the [PAN guide](../pan.md). For experiments,
each result below the atlas identifies the image or test, the workload
and whether it ran on the handset or in a model. Historical lab patches,
private firmware and capture binaries are not distributed here.
