# PiOS documentation

Choose a guide by what you want to do. These guides describe the public PiOS source for the Multilaser VITA IV. Applications named as packages are built separately; a feature present in a driver is not necessarily available in every image.

| Task | Guide |
| --- | --- |
| Run PiOS without a handset; pick a test suite | [Build and test](development-notes.md) |
| Understand what was tested on a VITA IV | [Board and RAM boot](vita-iv.md), [measurements and evidence](experiments/README.md) |
| Get an IP address and SSH into the handset | [Bluetooth PAN and SSH/SFTP](pan.md), [OpenSSH config example](ssh-vita.conf) |
| Understand the Cortex-M4 network worker | [M4 atlas](experiments/cm4-atlas/README.md), [integrated worker on hardware](experiments/cm4-atlas/net-live/README.md), [PAN measurements](pan-validation.md) |
| Fetch an HTTPS page | [Trust store, clock and client limits](https.md) |
| Boot from NOR, update or recover | [A/B boot](boot-ab.md), [board reset and NOR startup](vita-reset.md), [experimental 4 MiB layout](nor-v2.md), [read-only USB backup](vita-recovery-readonly.md), [crash reporting](crash.md) |
| Use the card and manage storage | [Filesystem](filesystem.md), [system layout](system-layout.md), [mounts and swap](fstab.md), [runtime storage](runtime-storage.md), [temporary sessions](temporary-sessions.md), [identify a file](file.md) |
| Install or develop software | [Package manager](pkg.md), [repository format](repository-v1.md), [apps and ELF ABI](apps.md), [demand paging](elf-paging.md), [credentials and memory ownership](credentials-memory.md) |
| Use a terminal or run a service | [Keypad](keypad-console.md), [boot messages](terminal-boot.md), [local session](local-session.md), [terminal connections](terminals.md), [shell and job control](sessions.md), [profiles](shell-profiles.md), [PTY devices](ptmx.md), [services](services.md), [companion actions](console-companion.md) |
| Draw or deliver input | [Display API](display.md), [window server](display-server.md), [display idle policy](display-idle.md), [keypad light](keypad-light.md), [user input devices](uinput.md) |
| Use other peripherals | [Speaker and PCM](audio.md), [Bluetooth A2DP](a2dp-audio.md), [microphone](microphone.md), [vibrator](vibrator.md), [battery and charging](battery.md), [real-time clock](rtc.md), [SIM](sim.md) |

For source attribution and an overview of what PiOS itself implements, see the [project README](../README.md).
