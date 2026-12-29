# Internet and SSH over Bluetooth PAN

The VITA is a Bluetooth Classic PAN **client** (PANU). A phone with Bluetooth tethering enabled, or a Linux Network Access Point (NAP), provides a routed IPv4 link. SSH, SFTP and HTTPS run on the VITA; the tethering peer does not run a PiOS proxy. On hardware the PiOS Cortex-M4 worker negotiates PAN control and runs a compact IP stack alongside the original radio controller. The ARM9 still runs BTstack's HCI/L2CAP host, its own IP stack, SSH/SFTP and bulk HTTP. See the [M4 integration](experiments/cm4-atlas/net-live/README.md) for the boundary and evidence.

## Prepare the device

1. Build the PAN image with `make arm`. For a first hardware RAM boot, first check the [board data, USB tools and manual RAM-boot command](development-notes.md#hardware-inputs-and-safety); the build alone is not a flash or boot command. If a configured USB watcher owns the port, queue the image with `make queue-usb` instead of starting a second loader.
2. On a Linux workstation, mount the intended FAT microSD. Run `python3 tools/pan_card.py MOUNTPOINT` with its actual mount point to provision an SSH host identity and a unique root password. An optional Classic peer address after the mount point preselects a NAP. The provisioner preserves an existing identity and refuses an incomplete pair or a conflicting saved peer. Unmount the card cleanly before inserting it in the VITA.
3. Enable Bluetooth tethering on the peer and make it discoverable. Boot PiOS. On the local keypad terminal (`tty1`), run `bt scan`, wait for it to finish and run `bt list`. Pick the **tethering device**, not just any discoverable radio. For result 1 use `bt pair 1`, accept pairing on the peer and then use `bt connect`. `bt connect 1` attempts PAN immediately and pairs if required. Disconnect an active link before starting a new scan.
4. Run `bt status`, `bt cm4` and `net` on the handset. A paired radio is not yet an IP connection: wait for a DHCP lease. From a computer with a route to the assigned address, connect with `ssh root@VITA_IP` (replace `VITA_IP`; default port 22). Verify the host key through a trusted path before accepting it. Some phones isolate tethered clients or do not route their Wi-Fi LAN to the PAN subnet.

On an **installed NOR system**, the radio also needs a private rolling boot seed on the card; the card provisioner above does not create it. Follow [first NOR boot: local shell versus networking](vita-reset.md#first-nor-boot-local-shell-versus-networking). A USB RAM boot receives fresh randomness from the loader instead.

An SSH session runs a real PiOS shell. Try `uname`, `pwd` or `get http://example.com/`. For `get https://…`, provision the [clock and CA trust](https.md) first. HTTP and HTTPS return a text preview, not a downloaded file. [Packages](pkg.md) use a separate verified installer.

## Paired devices and services

| On the handset | Effect |
| --- | --- |
| `bt paired` | List saved bonds. A star marks the selected peer; `P1` etc. are local to this boot, independent of scan numbers. |
| `bt disconnect` / `bt connect` | Pause automatic retry (closes current sessions) / resume the preferred target. |
| `bt connect P2` / `bt forget P2` | Connect to a saved peer or remove just that bond locally. Disconnect before switching or forgetting; check the address first. |
| `bt fallback on` / `bt fallback off` | Opt in/out of retrying other **already paired** gateways. This is a peer-selection policy, not the M4-to-ARM9 DHCP fallback. |
| `service --status-all`, `service sshd status` | List services or inspect the listener and session counters. |
| `bt off` / `bt on` | Stop/start the Bluetooth stack. Stopping it ends PAN; this is not proof that the radio has been electrically powered down. |
| `service sshd restart` | Reload the server configuration and close current SSH sessions without intentionally disconnecting PAN. Make the change locally. |

Changing the selected peer, scanning and disruptive actions require the local console. Status is readable remotely. Automatic peer fallback is off by default. With two valid bonds and fallback enabled, a connection failure or a 60-second wait without DHCP can trigger another paired peer. It does not interrupt a working network to find a faster one, nor change the saved preference on an automatic connection. It does not migrate sessions.

Bluetooth bonds, the SSH host key and the password verifier on the card are **private**. On a [promoted card](system-layout.md) the preferred peer and host identity live under `/etc/bluetooth/` and `/etc/ssh/`; unmarked cards still use the flat paths in the [configuration schema](../include/pios/sysconfig.def). FAT does not provide Unix permission protection. Never publish an initialized card image.

## SSH client keys and remote commands

The server accepts plain OpenSSH Ed25519 and ECDSA P-256 user keys. Put the **public** key line in `/root/.ssh/authorized_keys` on the card; retain the private key on the client. Only root login is implemented. The supported server configuration is a small subset of OpenSSH, with these defaults when `/etc/ssh/sshd_config` is absent:

```text
Port 22
PermitRootLogin yes
PubkeyAuthentication yes
PasswordAuthentication yes
AuthorizedKeysFile .ssh/authorized_keys
MaxAuthTries 6
```

Use one unquoted value per directive. Unknown, repeated or invalid directives stop startup. The key file must be directly beneath `/root/.ssh/`; key options and certificates are not supported. Before setting `PermitRootLogin prohibit-password`, verify a separate key-only login, for example `ssh -o BatchMode=yes -o IdentitiesOnly=yes -i ~/.ssh/id_ed25519_vita root@VITA_IP`. Apply changes from tty1. Do not expose a development handset's administrative listener to the public internet.

```sh
ssh root@VITA_IP 'uname'
printf 'hello\n' | ssh -T root@VITA_IP 'cat | cat'
ssh -tt root@VITA_IP 'top'
```

An exec request runs one PiOS shell command line in `/root`. Without a PTY, stdin, stdout and stderr are separate pipes; with `-tt`, terminal job control is available and output streams are combined. [Shell and job control](sessions.md) · [Sample client config](ssh-vita.conf)

### File transfer over SSH

```text
sftp root@VITA_IP
sftp> ls /sd
sftp> get /sd/example.bin
sftp> put local.bin /sd/new-file.bin
```

Modern `scp` uses SFTP and works; legacy `scp -O` is not supported. The SFTP v3 server starts at `/sd`. It can read ordinary public card files, resume downloads and create **new** files in existing writable directories. It refuses to overwrite, delete or rename files, create directories, or export private homes, system/hidden entries, temporary files or swap. A failed upload may leave a partial new file; choose a new name on retry. The administrative SSH shell has a different access policy. To fetch a private-home screenshot without exposing the whole directory, use [the bounded PNG exporter](../tools/screenshot_fetch.py) over authenticated SSH.

### SSH through a tethering Android phone

If a trusted workstation has a single authorized ADB target and Android allows connections to its tethered clients, [`tools/vita-adb-ssh`](../tools/vita-adb-ssh) carries OpenSSH through the phone's PAN interface. Set `VITA_BT_ADDRESS` to the handset Bluetooth address and `VITA_HOST_ALIAS` to the existing, verified known-hosts entry. Set `VITA_IDENTITY` if the client key is not at the script's default location. Run `tools/vita-adb-ssh 'bt status'`. No public listener is opened; disable wireless debugging afterwards if it is no longer needed.

## Diagnose a missing lease or lost session

| Symptom | Check |
| --- | --- |
| Pairing succeeded; no IP | Verify tethering is enabled, not just Bluetooth. Check `bt status`, `bt cm4` and `net` locally. A USB boot confirmation is not a DHCP lease. |
| An IP exists; SSH cannot connect | Check routing/client isolation, `service sshd status`, card credentials and `dmesg` on tty1. If ping still works, inspect listener state before restarting the radio. |
| Transfer interrupted | Compare `bt stats`, `bt cm4` and `dmesg --all` before/after. A queue-full count can include retries; it is not a packet loss rate. A radio disconnect discards the connection and requires fresh sockets. |
| Need to isolate a slow transfer | Serve a known-size file on the NAP. With the separate `speedtest` app, run `speedtest http://HOST:8080/FILE`. Record file size, peer and concurrent load; this measures the HTTP body over **local** PAN, not the internet uplink. See [physical measurements](pan-validation.md). |

### Slow SD operations and CM4 takeover

A long ARM9 storage operation can delay its next mailbox poll. PiOS checks the published reply ID and guards before treating the request as late; `delayed` and `peak_ms` include **ARM9 scheduling time**, not just M4 execution. If the M4 stack fails on a still-open link, ARM9 DHCP can briefly retain a recently mirrored, eligible lease (up to 15 seconds from the sample). A negative DHCP response, different address, expired grace period or lost radio link can still end the session. M4 process sockets do not migrate. See the [delayed-poll test](experiments/cm4-atlas/net-live/README.md#delayed-mailbox-polling-during-sftp).

### SC6531E mailbox interrupts

IRQ29 signals received fragments; IRQ30 retires a host transmission. The controller's HCI completed-packet events account for ACL credits separately. Only the network task calls BTstack. `bt stats` reports host queues and IRQ observations; `bt radio` queries RSSI, link quality, failed contacts and the local supervision timeout. RSSI here is a relative BR/EDR reading, not an absolute dBm measurement. Read-only register snapshots do not measure RF power. [Mailbox implementation](../net/pan/mail_irq.h) · [Physical observations](pan-validation.md)

## Verification

- `make check-emulator-ssh` runs an OpenSSH client against the ARM virtual guest. `make check-pan` also checks injected pairing events, bond and server policy, SSH/SFTP and package streaming; see [test prerequisites](development-notes.md). Neither measures RF.
- `bt cm4` is read-only. On physical hardware with an active M4 lease, `bt resolve HOST` exercises its process-owned resolver. `bt tcp 8080` expects the lab HTTP fixture on the gateway; `bt udp 53` expects a DNS responder there. These are not generic speed tests or a full POSIX sockets API.
- For the compact M4 stack, process socket operations and dual-CPU replay see the [atlas](experiments/cm4-atlas/README.md). For native HTTPS verification and its fixture, see [HTTPS](https.md).
