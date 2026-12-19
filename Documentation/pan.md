# Bluetooth tethering and SSH on the VITA

The optional PAN image runs BTstack (Bluetooth Classic PANU/BNEP), lwIP
(IPv4, DHCP, DNS, TCP and ICMP) and wolfSSH with wolfCrypt on the ARM CPU.
One SSH connection and outbound network traffic share the same Bluetooth
link to a Network Access Point (NAP). No PiOS broker runs on the gateway.
Use this build locally for personal development. The pinned dependencies
and their upstream license files live under build-pan-src after make pan.

## Prepare the device

1. Install the usual ARM build dependencies, Git and OpenSSL. Run
   `make -j4 pan`. This produces `build-pan/pios.bin` independently of
   the normal USB queue. See tools/pan_deps.py for the pinned revisions.
2. Enable Bluetooth tethering on the phone that will provide internet.
   Find its **Classic Bluetooth address**, for example with
   `bluetoothctl devices Paired` on a computer already paired with it.
3. Mount the VITA microSD on Linux and run
   `python3 tools/pan_card.py MOUNTPOINT BLUETOOTH_ADDRESS`.
   Enter a unique root password at the prompt. This creates /root,
   /etc/nap.mac (six binary address bytes), /etc/host.der (P-256 host
   key) and /etc/ssh.pwd (salt and PBKDF2-HMAC-SHA256 verifier). Existing
   credentials are preserved. To switch gateways move nap.mac and nap.key
   aside first. Unmount cleanly and insert the card into the VITA.
4. Ensure the USB watcher is stopped before loading manually. With the
   phone disconnected run `make boot-pan`. Follow the loader prompt.
   The USB loader supplies a fresh random seed and exits after provisioning.
   Accept pairing on the tethering device if prompted. PiOS attempts to
   save the bond in /etc/nap.key when BNEP opens.
5. Run `bt status`, `net` and `dmesg` locally. Once a DHCP address appears,
   run `ssh root@IP` from a device with a route to that address. Verify
   the host key before accepting it. The server listens on TCP port 22.
   The tethering device may isolate downstream peers. A computer on its
   Wi-Fi network needs routing and forwarding to the Bluetooth subnet.
   A Linux computer acting as the NAP can connect from its PAN interface.

Try these commands inside the PiOS shell.

```sh
pwd
net
ping
```

Press Ctrl+C and run `get http://example.com/`. HTTP returns a printable
preview of up to 96 bytes. The PAN implementation supports explicit HTTP
URLs, DNS and ping. HTTPS, package downloads over PAN, general user sockets,
SSH exec requests, port forwarding and SFTP are outside this build. Use an
interactive SSH session. Network requests are serviced serially alongside
the SSH connection. There is one root login slot. Login verification and key
exchange run on the CPU and can delay other tasks. Avoid exposing this
development server to the public internet.

## Validation

Install libslirp, pkg-config and OpenSSH for `make check-pan`. The test builds
a separate ARM image with a virtual Ethernet interface. A Linux OpenSSH
client connects through libslirp port forwarding to the emulated ARM SSH
server. The test uses a temporary FAT image, obtains a DHCP lease, logs in,
checks /root, pings the gateway, sends Ctrl+C and fetches a chunked HTTP
response. Use `PIOS_LIVE_TEST=1 make check-pan` to also fetch example.com.
The radio transport, pairing, Android routing and physical performance
require a device test. The virtual network does not exercise those layers.

For the running USB watcher, use `make queue-pan` instead of manual boot.
The loader checks a SHA-256-specific .direct marker before opening Bluetooth.
Prepare the microSD before connecting the phone. Without etc/nap.mac the PAN
boot cannot initialize the network.

## USB first boot

A queued direct image can have a private sibling file named after the image
SHA-256 digest with suffix `.pan`. Use `tools.pan_card.setup_record` with six
address bytes in display order and a password. The loader includes this
179-byte record in the CRC-checked live.bin and removes the sidecar after
USB confirms startup. The ARM kernel checks the FAT before creating /etc,
/root, nap.mac, host.der and ssh.pwd. Existing files must match exactly.
The USB startup message does not confirm a DHCP lease. Check `net` on tty1.
