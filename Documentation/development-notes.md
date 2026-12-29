# Building and testing PiOS

Run the commands from the project root on Linux. Choose the test for the claim you want to make: a successful ARM build is not a boot test, a virtual NIC does not exercise Bluetooth, and the native shell simulator does not exercise the ARM MMU.

## Which build?

| Command | Result | Additional inputs |
| --- | --- | --- |
| `make legacy-arm` | ARM image without PAN in `build-legacy/`. Used by the public core tests. | Host toolchain only |
| `make arm` (also `make`) | PAN-enabled RAM-loadable `build/pios.bin`, symbols in `build/arm/pios.elf`; also builds the M4 worker. No USB or NOR I/O. | Pinned networking dependencies |
| `make sim` | Native host shell simulator. Not the guest kernel. | Host toolchain |
| `make emulator` | Window, keypad and guest OpenSSH session. ARM instructions run in Unicorn; libslirp supplies the virtual gateway. | Networking dependencies, libslirp, host tools below |
| `make check-live-v2` | Host A/B update, interrupted writes and rollback on both experimental banks | Native C compiler, no dumps |
| `make check-nor-v2` | [Experimental NOR layout](nor-v2.md) in ARM emulation, including extraction above 1 MiB | Same private inputs as vita-kernel. Set `VITA_BACKUP` to the external directory containing the paired reads and manifest. |
| `make vita-kernel` | Separate NOR kernel build, including the packed `build-vita/zImage`. Does not install it. | Two matching board dumps, `FPHELPER` and liblz4; see [NOR guide](vita-reset.md) |

Install GNU Make, a native C compiler, Clang with the ARM target, LLD, `llvm-nm`, `llvm-objcopy`, `llvm-size` and Python 3. The Makefile invokes `uv` for Python test and emulator dependencies. For PAN, Git fetches four exact revisions into `build-pan-src/`; [the fetcher](../tools/pan_deps.py) is also the authoritative list of revisions. The virtual network and SSH tools need pkg-config, libslirp headers, dosfstools, OpenSSL and OpenSSH. The interactive window needs a graphical Linux session; Noto fonts are optional. The headless emulator test also uses the iproute2 tool `ss`. `make emulator SSH_PORT=2223` changes the default loopback port 2222. Open a second host terminal and use `make emu-console` for the same guest.

## Pick a test

| What you want to verify | Command and boundary |
| --- | --- |
| CPU exceptions, processes, credentials, MMU and memory pressure | `make check-core check-mm`: headless ARM/Unicorn tests used by [CI](../.github/workflows/core.yml). No handset or stock ROM required. |
| SD-backed root, temporary sessions, quotas and reaping | `make check-fhs`: ARM ELFs and FatFs against disposable images, not a test of the physical card controller. |
| SSH in the windowed emulator | `make check-emulator-ssh`: OpenSSH/libslirp to the ARM guest; handy before testing a radio. |
| PAN, pairing, SSH/SFTP and package streaming | `make check-pan`: ARM virtual NIC, host protocol fixtures and injected events; requires the external `speedtest` app source via `PIOS_APPS`. See [PAN](pan.md). |
| M4 controller/ARM9 interaction | `make check-cm4 ROM=/absolute/path/to/cm4.rom.bin`: replay needs your matching ROM **and** IRAM/pSRAM inputs. See [controller atlas](experiments/cm4-atlas/README.md). This is not an RF test. |
| All configured suites | `make check-all` includes suites that need private fixtures, external apps and extra system libraries. It is not the fresh-checkout smoke test. |

The [top-level Makefile](../Makefile) defines the commands and their dependencies; the [ARM Makefile](../arch/arm/Makefile) selects the production, legacy, virtual NIC and NOR objects. `PIOS_APPS` defaults to `../pios-repository/apps` and can be set to the absolute path of a compatible separate app source tree. Core tests do not imply that those packages were built or installed.

## Hardware inputs and safety

The public tree does not contain personal card contents, a flash backup or proprietary controller firmware. `make verify` checks the manifest under the untracked `backup/`; `make check`, `check-storage`, `check-firmware` and the physical RAM-boot workflow depend on local data. The board tools expect your own two matching 4 MiB reads; the M4 replay separately expects the controller images named in [its harness](../tests/cm4/replay.py). Do not synthesize missing dumps, publish factory NV data or treat hashes from another phone as a backup.

For the USB RAM boot, supply an absolute `FPHELPER` path and a matching external `BIN` directory with `spd_dump`, `nor_fdl1.bin` and `servidor`. The [host loader](../tools/boot.py) constructs board/controller provisioning data from your verified dumps. Only when those inputs and a [prepared card](pan.md#prepare-the-device) are available, and no USB watcher owns the port, start with the handset disconnected:

```sh
make boot FPHELPER=/absolute/path/to/fphelper BIN=/absolute/path/to/usb-helpers
```

At the loader prompt, hold **1** on the powered-off handset and connect USB. This sends the image to RAM; network pairing and credential setup may still write to the card. It is not a NOR installation. A configured watcher uses `make queue-usb` instead of the manual boot command. For persistent boot read [A/B boot](boot-ab.md) and [NOR/reset](vita-reset.md).

## Finding the implementation

- [Board init](../init/main.c) starts the console, processes, storage and services. [ARM](../arch/arm/) defines exception entry, MMU and user/kernel link layouts.
- [Kernel](../kernel/), [memory management](../mm/), [filesystem](../fs/) and [user runtime](../usr/) implement the process and storage ABI. Shared contracts live in [`include/pios/`](../include/pios/).
- [Bluetooth driver](../drivers/bluetooth/), [M4 worker](../net/cm4/), [PAN host](../net/pan/) and [SSH server](../net/ssh/) show which processor owns each network layer. [Experiments](experiments/README.md) distinguishes emulator fixtures from measured hardware results.
- [Boot](../boot/) contains slot selection and board-specific startup. [Tools](../tools/) contains host-side build, emulator and recovery utilities. For capabilities and limits of a specific driver, use the [subsystem index](README.md).
