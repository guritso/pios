"""Run the native client and ARM remoted over a packet socket with a FAT card."""
import socket
import subprocess
import sys
import tempfile
from pathlib import Path

from pyfatfs.PyFatFS import PyFatFS
from nacl.pwhash import argon2id

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita


def connect(vita, password, action):
    host, client = socket.socketpair(type=socket.SOCK_SEQPACKET)
    with host, client:
        host.settimeout(5)
        fd = client.fileno()
        with subprocess.Popen(["build/test-direct", str(fd), password, action],
                              pass_fds=[fd], stderr=subprocess.PIPE) as proc:
            client.close()
            while data := host.recv(512):
                reply = vita.packet(data)
                if not reply:
                    break
                host.sendall(reply)
            host.close()
            error = proc.communicate(timeout=5)[1]
            if password == "test":
                assert proc.returncode == 0, error
            else:
                assert proc.returncode != 0 and b"no valid Bluetooth reply" in error


with tempfile.TemporaryDirectory() as folder:
    path = Path(folder) / "test.img"
    subprocess.run(["mkfs.fat", "-C", "-F", "16", path, "16384"], check=True)
    init = ["build/vita", "--init-card", folder]
    subprocess.run(init, input=b"test\ntest\n", start_new_session=True,
                   capture_output=True, check=True)
    assert (Path(folder) / "root").is_dir()
    record = (Path(folder) / "etc/vita.key").read_bytes()
    assert record[:4] == b"VBT2" and len(record) == 52
    assert record[20:] == argon2id.kdf(32, b"test", record[4:20], opslimit=2, memlimit=64 << 20)
    assert subprocess.run(init, input=b"other\nother\n", start_new_session=True,
                          capture_output=True).returncode != 0
    assert (Path(folder) / "etc/vita.key").read_bytes() == record
    with PyFatFS(str(path)) as fs:
        fs.makedir("etc")
        fs.makedir("root")
        fs.writebytes("etc/vita.key", record)
    for password, action in (("wrong", "save"), ("test", "save"), ("test", "read")):
        v = Vita(path, direct=True)
        try:
            connect(v, password, action)
        finally:
            v.close()
    subprocess.run(["fsck.fat", "-n", path], check=True)
