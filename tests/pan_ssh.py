"""Linux OpenSSH to the emulated ARM TCP listener via a virtual DHCP gateway."""
import logging
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
from http.server import HTTPServer, BaseHTTPRequestHandler
from pathlib import Path
from pyfatfs.PyFatFS import PyFatFS


sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita
from pan_card import setup_record

logging.basicConfig(level=logging.INFO)


def run(folder):
    card = folder / "card.img"
    subprocess.run(["mkfs.fat", "-C", "-F", "16", card, "16384"], check=True)
    identity = folder / "test_key"
    wrong = folder / "wrong_key"
    for key in (identity, wrong):
        subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-f", str(key)], check=True)
    public = identity.with_suffix(".pub").read_bytes()
    with PyFatFS(str(card)) as fs:
        fs.makedirs("/root/.ssh")
        fs.makedirs("/etc/ssh")
        fs.writebytes("/etc/motd", b"Welcome from the test card.\n")
        fs.writebytes("/root/.ssh/authorized_keys", public)
        fs.writebytes("/etc/ssh/sshd_config", b"Port 22\nPubkeyAuthentication yes\nPasswordAuthentication yes\nPermitRootLogin yes\nAuthorizedKeysFile .ssh/authorized_keys\n")
        fs.writebytes("speed.elf", Path("build/speedtest.elf").read_bytes())
    setup = setup_record(bytes(range(6)), "testpass")
    if "--syscfg3" in sys.argv:
        # Upgrade a previously provisioned card, no new identity. Pin the
        # exact pre-migration host key for the real OpenSSH handshake below.
        with PyFatFS(str(card)) as fs:
            for path, value in [("/etc/host.der",setup[58:179]),("/etc/ssh.pwd",setup[10:58]),
                                ("/etc/nap.mac",setup[4:10])]:
                fs.writebytes(path,value)
        backup=folder / "pre-layout.img"
        shutil.copyfile(card,backup)
        subprocess.run([sys.executable,"tools/migrate_sysconfig.py",str(backup),"--image",
                        str(card),"--apply","--all-readers-v3"],check=True)
    pem=subprocess.run(["openssl","ec","-inform","DER","-pubout"],input=setup[58:179],
                       capture_output=True,check=True).stdout
    known=subprocess.run(["ssh-keygen","-i","-m","PKCS8","-f","/dev/stdin"],input=pem,
                         capture_output=True,check=True).stdout
    (folder/"hosts").write_bytes(b"pios-syscfg-fixture "+known)
    vita = Vita(card, build="build-pan-test")
    vita.call("fstab_boot")
    vita.cpu.mem_write(vita.buffer, os.urandom(32) + setup)
    status = vita.call("loop_start", vita.buffer)
    assert status == 0, (status, "check logs")
    def local(line):
        vita.cpu.mem_write(vita.buffer, line.encode() + bytes(1))
        vita.call("shell_service", 0, vita.buffer, vita.buffer + 256)
        return bytes(vita.cpu.mem_read(vita.buffer + 256, 208)).split(bytes(1))[0].decode().rstrip("\n")

    keys = local("cat /root/.ssh/authorized_keys")
    assert keys.count("ssh-ed25519") == 1 and public.split()[1].decode() in keys, keys
    assert "PubkeyAuthentication yes" in local("cat /etc/ssh/sshd_config")
    status_all = local("service --status-all")
    assert status_all == "sshd active", repr(status_all)
    assert local("service sshd stop") == "sshd stopping"
    vita.call("schedule", 0)
    assert "sshd off" in local("service sshd status")
    assert local("sshd") == "sshd starting"
    vita.call("schedule", 0)
    assert "sshd listening" in local("service sshd status")
    assert local("service sshd restart") == "sshd restarting"
    vita.call("schedule", 0)
    vita.call("schedule", 0)
    assert local("service --status-all") == "sshd active"
    assert "ENOENT" in local("service missing status")
    print("Local service lifecycle OK", flush=True)
    helper = folder / "askpass"
    helper.write_text("""#!/bin/sh
if mkdir "$0.tried" 2>/dev/null; then
    echo wrongpass
else
    touch "$0.retry"
    echo testpass
fi
""")
    helper.chmod(0o700)
    transfers = {path: threading.Event() for path in ("/fixed", "/chunked", "/drop")}
    class Handler(BaseHTTPRequestHandler):
        def send_test(self):
            chunked = self.path == "/chunked"
            self.send_response(200)
            self.send_header("Transfer-Encoding" if chunked else "Content-Length",
                             "chunked" if chunked else "1048576")
            self.end_headers()
            def send_block(n):
                if chunked:
                    self.wfile.write(f"{n:x}\r\n".encode())
                self.wfile.write(b"x" * n)
                if chunked:
                    self.wfile.write(b"\r\n")
            try:
                sent = 0
                while sent < 16:
                    send_block(4096)
                    sent += 1
                    if transfers[self.path].wait(0.05):
                        break
                if not transfers[self.path].wait(5):
                    return
                while sent < 256:
                    send_block(4096)
                    sent += 1
                if chunked:
                    self.wfile.write(b"0\r\n\r\n")
            except (BrokenPipeError, ConnectionResetError):
                pass

        def do_GET(self):
            if self.path in transfers:
                self.send_test()
                return
            self.send_response(200)
            self.send_header("Transfer-Encoding", "chunked")
            self.end_headers()
            self.wfile.write(b"4\r\narm-\r\n7\r\nhttp-ok\r\n0\r\n\r\n")

    with socket.socket() as reservation:
        reservation.bind(("127.0.0.1", 0))
        port = reservation.getsockname()[1]
    peer, gateway = socket.socketpair(type=socket.SOCK_SEQPACKET)
    with peer, gateway, subprocess.Popen(["build-pan-test/gateway", str(port)], stdin=gateway) as gw, \
            HTTPServer(("127.0.0.1", 0), Handler) as http:
        gateway.close()
        threading.Thread(target=http.serve_forever, daemon=True).start()
        peer.settimeout(.003)
        active_port = dead_port = None
        def step(tick):
            nonlocal active_port
            assert gw.poll() is None, gw.returncode
            try:
                data = peer.recv(1600)
            except TimeoutError:
                data = b""
            # Blackhole one SSH flow, including FIN/RST. Leave HTTP, ICMP
            # and a second SSH connection on the same NIC untouched.
            if data[12:14] == b"\x08\x00" and data[23] == 6:
                off = 14 + 4 * (data[14] & 15)
                if data[off+2:off+4] == b"\x00\x16":
                    if data[off:off+2] == dead_port:
                        data = b""
                    else:
                        active_port = data[off:off+2]
            if data:
                vita.cpu.mem_write(vita.buffer, data)
            vita.call("schedule", tick * 10)
            n = vita.call("loop_io", vita.buffer, len(data))
            assert n <= 1600, n
            if n:
                frame = vita.cpu.mem_read(vita.buffer, n)
                if dead_port and frame[12:14] == b"\x08\x00" and frame[23] == 6:
                    off = 14 + 4 * (frame[14] & 15)
                    if frame[off:off+4] == b"\x00\x16" + dead_port:
                        return
                peer.sendall(frame)
        try:
            for tick in range(1500):
                step(tick)
                if vita.cpu.mem_read(vita.addr["online"], 1)[0]:
                    break
            else:
                raise AssertionError("No DHCP lease")
            print("DHCP lease acquired", flush=True)
            cmd = ["ssh", "-F", "/dev/null", "-tt", "-o", "StrictHostKeyChecking=yes",
                   "-o", "HostKeyAlias=pios-syscfg-fixture",
                   "-o", "UserKnownHostsFile=" + str(folder / "hosts"), "-o",
                   "PreferredAuthentications=publickey,password", "-o", "IdentitiesOnly=yes",
                   "-o", "IdentityAgent=none", "-i", str(wrong), "-p", str(port),
                   "root@127.0.0.1"]
            env = dict(os.environ, SSH_ASKPASS=str(helper), SSH_ASKPASS_REQUIRE="force", DISPLAY=":0")
            proc = subprocess.Popen(cmd, env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                    start_new_session=True)
            os.set_blocking(proc.stdout.fileno(), False)
            result = b""
            sent = 0
            for t in range(tick+1,tick+8500):
                step(t)
                result += proc.stdout.read() or b""
                if proc.poll() is not None:
                    break
                if not sent and b"$" in result:
                    assert b"~ $ " in result, result
                    assert b"Welcome to PiOS " in result and b"Memory " in result and b"Uptime " in result, result
                    assert result.count(b"Welcome from the test card.") == 1, result
                    proc.stdin.write(b"top\r")
                    proc.stdin.flush()
                    sent = 11
                if sent == 11 and b"PPID" in result:
                    assert b"\x1b[?1049h\x1b[?25l" in result
                    proc.stdin.write(b"q")
                    proc.stdin.flush()
                    sent = 12
                if sent == 12 and b"\x1b[?1049l\x1b[?25h" in result:
                    proc.stdin.write(b"cd /etc\rpwd\rcd\rpwd\rping 10.0.2.2\r")
                    proc.stdin.flush()
                    sent = 1
                if sent==1 and b"time=" in result:
                    assert b"/etc $ " in result, result
                    assert b"cd /etc\r\n/etc $ " in result, result
                    assert b"cd\r\n~ $ " in result, result
                    proc.stdin.write(f"\x03get http://10.0.2.2:{http.server_port}/\r".encode())
                    proc.stdin.flush()
                    sent = 2
                if b"arm-http-ok" in result and b"/root" in result and sent == 2:
                    proc.stdin.write(f"/sd/speed.elf http://10.0.2.2:{http.server_port}/fixed\r".encode())
                    proc.stdin.flush()
                    sent = 3
                if sent == 3 and re.search(rb"Speedtest [0-9]+% [1-9][0-9]*/1048576 B [0-9]+ (?:KiB|B)/s", result):
                    assert b"HTTP 200 1048576B" not in result
                    transfers["/fixed"].set()
                    sent = 4
                if sent == 4 and b"HTTP 200 1048576B" in result:
                    proc.stdin.write(f"/sd/speed.elf http://10.0.2.2:{http.server_port}/chunked\r".encode())
                    proc.stdin.flush()
                    sent = 5
                if sent == 5 and re.search(rb"Speedtest [1-9][0-9]* B [0-9]+ (?:KiB|B)/s", result):
                    assert result.count(b"HTTP 200 1048576B") == 1
                    transfers["/chunked"].set()
                    sent = 6
                if sent >= 6 and result.count(b"HTTP 200 1048576B") == 2:
                    if not os.getenv("PIOS_LIVE_TEST") or b"<!doctype html>" in result.lower():
                        assert (folder / "askpass.retry").exists()
                        print(result[-1300:], flush=True)
                        proc.stdin.write(f"/sd/speed.elf http://10.0.2.2:{http.server_port}/drop\r".encode())
                        proc.stdin.flush()
                        result = b""
                        sent = 8
                        continue
                    if sent == 6:
                        proc.stdin.write(b"get http://example.com/\r")
                        proc.stdin.flush()
                        sent = 7
                if sent == 8 and re.search(rb"Speedtest [0-9]+% [1-9][0-9]*/1048576 B", result):
                    print("Killing SSH client mid-transfer", flush=True)
                    assert active_port
                    if os.getenv("PIOS_SILENT_DROP"):
                        dead_port = active_port
                    proc.kill()
                    proc.wait(timeout=5)
                    transfers["/drop"].set()
                    cmd[cmd.index(str(wrong))] = str(identity)
                    cmd[cmd.index("PreferredAuthentications=publickey,password")] = "PreferredAuthentications=publickey"
                    cmd[1:1] = ["-o", "BatchMode=yes"]
                    proc = subprocess.Popen(cmd, env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                            start_new_session=True)
                    os.set_blocking(proc.stdout.fileno(), False)
                    sent, result = 9, b""
                if sent == 9 and b"$" in result:
                    assert b"Welcome to PiOS " in result and b"Memory " in result and b"Uptime " in result, result
                    assert result.count(b"Welcome from the test card.") == 1, result
                    proc.stdin.write(b"service sshd status\rservice sshd stop\rbt stats\rbt scan\rping 10.0.2.2\r")
                    proc.stdin.flush()
                    sent = 10
                if sent == 10 and b"time=" in result:
                    print(result[-700:], flush=True)
                    expected = 2 if dead_port else 1
                    assert f"sshd listening clients {expected}".encode() in result, result
                    assert result.count(b"EPERM") >= 2 and b"pbuf" in result
                    assert local("service sshd stop") == "sshd stopping"
                    vita.call("schedule", (t + 1) * 10)
                    assert "sshd off clients 0" in local("service sshd status")
                    assert vita.cpu.mem_read(vita.addr["online"], 1)[0]
                    print("SSH reconnect, gateway ping and local stop with DHCP retained OK")
                    return
            raise AssertionError((sent, result[-400:]))
        finally:
            for event in transfers.values():
                event.set()
            peer.shutdown(socket.SHUT_WR)
            gw.wait(timeout=5)
            http.shutdown()
            if "proc" in locals():
                proc.terminate()
                proc.wait(timeout=5)
            vita.close()


with tempfile.TemporaryDirectory() as tmp:
    run(Path(tmp))
