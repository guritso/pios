<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="Documentation/boot-logo.svg">
    <img src="Documentation/boot-logo-light.svg" alt="PiOS boot logo" width="120">
  </picture>
</p>

# PiOS for the VITA IV

PiOS is a small operating system for the **Multilaser VITA IV**, a keypad phone with an SC6531E, 4 MiB of pSRAM and 4 MiB of NOR flash. It runs its own ARM9 kernel and user processes. A phone or computer sharing its internet connection over Bluetooth can give the VITA an IPv4 address of its own: you can SSH **into the handset**, run its shell, or fetch an HTTPS page **from the handset**. PiOS is not a Linux port and does not implement the Linux or POSIX ABI.

## Internet over Bluetooth: two processors, one radio

The Cortex-M4 normally runs the Bluetooth controller. PiOS keeps that controller running and adds a small network worker **on the M4 itself**. The worker and ARM9 exchange requests and replies through a shared mailbox. The peer is a standard Bluetooth Classic Network Access Point (NAP); no PiOS application proxy is required.

| Where | What runs there |
| --- | --- |
| **Cortex-M4** | Original radio controller plus the PiOS worker: outgoing PAN client (PANU) control decisions and a compact lwIP stack for ARP, DHCP, DNS and selected IPv4 TCP/UDP sockets. |
| **ARM9** | Kernel, drivers, user applications and the BTstack host (HCI/L2CAP). Its separate lwIP stack handles ordinary TCP traffic, including bulk HTTP, SSH/SFTP and the transport for native HTTPS. It can take over DHCP/DNS when the M4 path is unavailable. |
| **Tethering peer** | Supplies the network and routes packets. SSH and TLS terminate on the VITA, not on the peer. |

On a physical VITA IV, four concurrent TCP streams to the M4 echo service returned **16,384 bytes** byte-for-byte. On that boot, a separate 1 MiB HTTP transfer from a Linux NAP reached **231,218 B/s after reconnection**. The latter measures the complete local PAN path, not WAN speed or M4-only throughput. See the [integrated tests and conditions](Documentation/experiments/cm4-atlas/net-live/README.md), [M4 architecture and measurements](Documentation/experiments/cm4-atlas/README.md) and [PAN setup](Documentation/pan.md).

## What runs on the phone

- **Processes and a shell.** ARM ELF programs run in user mode with per-process MMU mappings, timer preemption, file descriptors, pipes and job control. The keypad terminal works locally; each SSH login has its own PTY. [Process and shell guide](Documentation/sessions.md)
- **Display and sound.** The native 128×160 RGB565 display supports a landscape console and graphical applications. PiOS provides a window service, PCM speaker playback, opt-in microphone capture and Bluetooth A2DP output. The graphical desktop and most standalone apps are separate packages, not part of every kernel image. [Display](Documentation/display.md) · [Audio](Documentation/audio.md) · [Applications](Documentation/apps.md)
- **Storage that fits the hardware.** A FAT microSD backs persistent files. PiOS overlays device and process files, executable lookup and temporary storage. Without a usable card, the NOR image can reach the resident recovery shell. [Filesystem](Documentation/filesystem.md) · [Card-free boot](Documentation/local-session.md)
- **Packages and boot.** The package manager verifies signed catalogs and packages. On a compatible, confirmed NOR installation, it can also stage a signed kernel update in the inactive A/B slot; a reboot tries the candidate without overwriting the running kernel. [Packages](Documentation/pkg.md) · [A/B boot](Documentation/boot-ab.md)

## Package repository

New builds use `http://pkg.guritso.qzz.io/stable` by default. Once connected, run `pkg -Sy` to verify and refresh the signed index, then `pkg -Sl` to list packages. A mirror saved on the microSD takes precedence. To switch an existing installation to the stable channel, run `pkg repo set http://pkg.guritso.qzz.io/stable` followed by `pkg -Sy`.

## Try it on Linux, without a phone

From the repository root:

```sh
make emulator
```

The window runs the ARM guest with an emulated LCD and keypad. Its SSH terminal connects to the guest through a virtual Ethernet interface, **not** through a simulated Bluetooth radio. Press **F6** to switch keyboard focus; **F2** toggles the display view. For another terminal, use `make emu-console` while the window is open.

Install GNU Make, a native C compiler, Clang/LLD and the LLVM tools, Python 3, `uv`, Git, pkg-config with libslirp development files, dosfstools, OpenSSL and an OpenSSH client. The first run fetches pinned networking sources and Python dependencies. For a headless start, the [CI](.github/workflows/core.yml) runs `make check-core check-mm`. See the [build and test guide](Documentation/development-notes.md) for prerequisites and what each test actually exercises.

## Using real hardware

Start with the [board guide](Documentation/vita-iv.md) and [PAN setup](Documentation/pan.md). **USB RAM boot and NOR installation are different operations.** The default `make arm` builds a RAM-loadable image; building it does not flash the phone. Hardware provisioning requires your own matching board/controller data and external host tools. Neither a stock firmware dump nor a ready-to-flash factory image is distributed here. Read the [recovery](Documentation/vita-recovery-readonly.md) and [NOR boot](Documentation/vita-reset.md) guides before considering a persistent installation.

Use [pios-usb](Documentation/pios-usb.md) for the unified USB menu and offline installation checks.

## Source and credits

Start in [`init/main.c`](init/main.c) for board startup, [`kernel/`](kernel/) and [`arch/arm/`](arch/arm/) for process execution, [`net/cm4/`](net/cm4/) and [`net/pan/`](net/pan/) for the dual-core network path. The [documentation index](Documentation/README.md) links the subsystem guides and reproducible evidence.

PiOS project code is [MIT-licensed](LICENSE). The board port uses [fpdoom](vendor/fpdoom/), the FAT implementation is [FatFs by ChaN](vendor/fatfs/README.md), and [Monocypher](crypto/monocypher.c) supplies signing primitives. The PAN build fetches [pinned versions](tools/pan_deps.py) of BTstack, lwIP, wolfSSH and wolfSSL. These components and the [Noto-derived font](drivers/video/LICENSE-Noto) retain their own licenses; the PiOS license does not relicense them or the original controller firmware.
