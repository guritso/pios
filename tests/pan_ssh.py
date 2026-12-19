"""Linux OpenSSH to the emulated ARM TCP listener via a virtual DHCP gateway."""
import logging
import os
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
from pan_card import credentials

logging.basicConfig(level=logging.INFO)


def run(folder):
    card = folder / "card.img"
    subprocess.run(["mkfs.fat", "-C", "-F", "16", card, "16384"], check=True)
    with PyFatFS(str(card)) as fs:
        fs.makedir("etc")
        fs.makedir("root")
        for name, data in credentials("testpass").items():
            fs.writebytes("etc/" + name, data)
    vita = Vita(card, build="build-pan-test")
    vita.call("fstab_boot")
    vita.cpu.mem_write(vita.buffer, os.urandom(32))
    status = vita.call("loop_start", vita.buffer)
    assert status == 0, (status, "check logs")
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
    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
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
        def step(tick):
            assert gw.poll() is None, gw.returncode
            try:
                data = peer.recv(1600)
            except TimeoutError:
                data = b""
            if data:
                vita.cpu.mem_write(vita.buffer, data)
            vita.call("schedule", tick * 10)
            n = vita.call("loop_io", vita.buffer, len(data))
            assert n <= 1600, n
            if n:
                peer.sendall(vita.cpu.mem_read(vita.buffer, n))
        try:
            for tick in range(1500):
                step(tick)
                if vita.cpu.mem_read(vita.addr["online"], 1)[0]:
                    break
            else:
                raise AssertionError("No DHCP lease")
            print("DHCP lease acquired", flush=True)
            cmd = ["ssh", "-F", "/dev/null", "-tt", "-o", "StrictHostKeyChecking=accept-new",
                   "-o", "UserKnownHostsFile=" + str(folder / "hosts"), "-o",
                   "PreferredAuthentications=password", "-p", str(port),
                   "root@127.0.0.1"]
            env = dict(os.environ, SSH_ASKPASS=str(helper), SSH_ASKPASS_REQUIRE="force", DISPLAY=":0")
            proc = subprocess.Popen(cmd, env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                    start_new_session=True)
            os.set_blocking(proc.stdout.fileno(), False)
            result = b""
            sent = 0
            for t in range(tick+1,tick+4000):
                step(t)
                result += proc.stdout.read() or b""
                if proc.poll() is not None:
                    break
                if not sent and b"$" in result:
                    proc.stdin.write(b"pwd\rping 10.0.2.2\r")
                    proc.stdin.flush()
                    sent = 1
                if sent==1 and b"time=" in result:
                    proc.stdin.write(f"\x03get http://10.0.2.2:{http.server_port}/\r".encode())
                    proc.stdin.flush()
                    sent = 2
                if b"arm-http-ok" in result and b"/root" in result:
                    if not os.getenv("PIOS_LIVE_TEST") or b"<!doctype html>" in result.lower():
                        assert (folder / "askpass.retry").exists()
                        print(result[-450:])
                        return
                    if sent == 2:
                        proc.stdin.write(b"get http://example.com/\r")
                        proc.stdin.flush()
                        sent = 3
            raise AssertionError(result[-300:])
        finally:
            peer.shutdown(socket.SHUT_WR)
            gw.wait(timeout=5)
            http.shutdown()
            if "proc" in locals():
                proc.terminate()
                proc.wait(timeout=5)
            vita.close()


with tempfile.TemporaryDirectory() as tmp:
    run(Path(tmp))
