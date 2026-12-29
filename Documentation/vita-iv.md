# Multilaser VITA IV board guide

PiOS is a freestanding OS for an SC6531E feature phone. Its ARM926EJ-S (ARMv5TE) runs the kernel, MMU, scheduler, drivers, user-mode ELF processes and shell. A **separate Cortex-M4** runs the handset's Bluetooth controller firmware and a bounded PiOS network worker. Neither the M4 nor the cellular DSP is a second application CPU for PiOS. The project is not a Linux port and does not provide a Linux ABI.

## Boot and memory

- **Emulator:** the [Unicorn board model](../tools/arm.py) runs compiled ARM code with modeled display, input, storage and selected peripherals. An emulated or virtual-NIC result does not establish RF, analog, watchdog or LCD behavior on hardware.
- **USB development:** the SC6531E download path loads PiOS into pSRAM. Volatile RAM boot is not a flash installation. The board-specific controller packet and USB tools must be supplied separately.
- **Installed system:** the [NOR reset loader](vita-reset.md) authenticates a confirmed or trial kernel, copies the stored payload into pSRAM and hands off. The physical VITA IV booted on battery without USB or microSD. A card is needed for persistent apps/settings and appropriately provisioned networking, not for the basic local boot. Do not use a USB development image as a NOR image.

The board has **4 MiB external pSRAM and 4 MiB NOR**, not 8 MiB of interchangeable application RAM. In the default PAN build:

| Address/range (end exclusive) | Purpose |
| --- | --- |
| `0x14000000` | Kernel image base. The linker permits image + BSS up to `0x14300000`; the actual end depends on the build. |
| End of image/BSS to `0x14364000` | Heap (normally about 512 KiB) then the page pool: stacks, page tables and user pages. Do not treat the whole linker range as permanently reserved. |
| `0x14364000–0x143b0000` | 304 KiB controller reservation, including a 64 KiB extension for the M4 worker. Not free application RAM. |
| `0x143b0000–0x143c0000` | ARM stack reservation; NOR handoff data uses its low end. |
| `0x143fc000` | Boot/kernel translation table near the top of pSRAM. |
| `0x00400000–0x00800000` | Per-process **virtual** window, backed on demand by 4 KiB pages. It is not extra physical RAM. |

Map sources: [linker](../arch/arm/vita.ld), [boot allocation](../init/main.c), [controller reservation](../drivers/bluetooth/bluetooth.h) and [virtual layout](../include/pios/layout.h). Optional compressed RAM/microSD [swap](fstab.md) backs eligible user pages; it cannot enlarge the MMU window or page out kernel, radio or scanout reservations.

## Peripherals and evidence

| Subsystem | What the driver does / what was established |
| --- | --- |
| [Display](display.md) and [keypad](keypad-console.md) | ID `0x7c89f0` selects the BOE ST7735S 128×160 profile. RGB565 is 40,960 bytes/frame; 160×128 is a rotated logical output. A physical LCD/overlay was observed. The power key is separate from the debounced matrix. |
| [Bluetooth PAN](pan.md) | One Classic ACL peer. The tested handset used tethering with native SSH/SFTP; this is not cellular data or a PC running the shell on the handset's behalf. |
| [Playback](audio.md) / [microphone](microphone.md) | Audible speech on internal speaker and A2DP sink; the opt-in local mono ADC reported a reproducible level rise across quiet/speech windows. These are distinct tests. No simultaneous local analog playback/capture. |
| [Battery](battery.md), [RTC](rtc.md), [keypad light](keypad-light.md) | Charger/ADC flags and voltage estimates observed; no measured pack capacity or net current. RTC advanced and retained time with battery attached, keypad lighting was visible. |
| [SIM](sim.md), [vibrator](vibrator.md) | Slot-1 read-only SIM protocol and timed vibrator driver have host/register-model coverage. No physical card result or VITA IV motor motion is claimed here. There is no implemented cellular network registration, voice/SMS or packet data service. |
| [Storage](filesystem.md) | FAT microSD backs persistent files and packages. Stock NV (`/stock`) is read-only to the filesystem; `/internal` is a volatile copy-on-write view. Explicit boot/update mechanisms for A/B NOR are separate from those filesystem paths. |

## BR/EDR flow control and throughput

The ARM9 [BTstack host](../net/pan/pan.c) owns HCI/ACL credit accounting and L2CAP; the [M4 worker](experiments/cm4-atlas/net-live/README.md) runs BNEP control policy and a small lwIP instance for selected ARP/DHCP/DNS/ICMP/TCP/UDP traffic. The [ARM9 classifier](../net/pan/rpc.inc) directs only selected packets to that instance. Ordinary SSH, SFTP and bulk HTTP still run on the ARM9 network stack. The M4 can acquire a lease for the shared link; ARM9 can fall back to DHCP. A fallback does not move an active M4 TCP socket to ARM9.

`bt status`, `bt stats` and `bt cm4` separate radio/link health, accounting and worker state. For a benchmark state the direction, payload bytes, timing endpoints and workload. A 1 MiB local HTTP transfer in the documented [physical PAN trials](pan-validation.md) is application payload through the full path, not M4-only performance or an over-the-air bit rate. `tools/bt_bench.py` targets the **legacy non-PAN bridge**, not the default PAN path.

## Working from the public source

[Start with the public build instructions](../README.md). Host tests and the ARM emulator are the first targets for a code change; the physical board dependencies are not needed to read the architecture or exercise synthetic peripherals. The bundled [FPDoom platform layer](../vendor/fpdoom/LICENSE) supplies SC6531E support; [FatFs](../vendor/fatfs/README.md) implements FAT; [pinned network sources](../tools/pan_deps.py) are fetched separately. Hardware-specific factory images, board dumps, pairing data and signing seeds are not distributed and must not be attached to a public bug report.
