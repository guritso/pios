"""Test key-only OpenSSH login on disposable ARM FAT images."""
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from pyfatfs.PyFatFS import PyFatFS

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from emulator_ssh import EmulatorSSH
from arm import Vita
from pan_card import setup_record


def check_config(folder):
    # Use the real ARM service startup and a fresh FAT for each policy.
    setup = setup_record(bytes(range(6)), "testpass")
    for i, (config, expected) in enumerate([
            (b"Port 2222\nPubkeyAuthentication no", "port 2222 keys 0 pass 1"),
            (b"PasswordAuthentication no", "port 22 keys 1 pass 0"),
            (b"Port 0", None),
            (b"PubkeyAuthentication maybe", None),
            (b"AuthorizedKeysFile ../other", None),
            (b"PermitRootLogin no", None),
            (b"UnsupportedDirective yes", None)]):
        card = folder / f"cfg{i}.img"
        subprocess.run(["mkfs.fat", "-C", "-F", "16", card, "16384"], check=True, capture_output=True)
        with PyFatFS(str(card)) as fs:
            fs.makedirs("/etc/ssh")
            fs.writebytes("/etc/ssh/sshd_config", config)
        v = Vita(card, build="build-pan-test")
        try:
            v.call("fstab_boot")
            v.cpu.mem_write(v.buffer, os.urandom(32) + setup)
            rc = v.call("loop_start", v.buffer)
            if expected is None:
                assert rc == 0xfffffffe, (config,rc)
            else:
                assert rc == 0
                v.cpu.mem_write(v.buffer, b"service sshd status\0")
                v.call("shell_service", 0, v.buffer, v.buffer+256)
                assert expected.encode() in v.cpu.mem_read(v.buffer+256, 208), config
        finally:
            v.close()
    print("ARM sshd_config port and login policy checks passed", flush=True)


def run(folder):
    identity = folder / "id_ed25519"
    if "PIOS_TEST_IDENTITY" in os.environ:
        identity = Path(os.environ["PIOS_TEST_IDENTITY"])
    else:
        subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-f", str(identity)], check=True)
    public = Path(str(identity) + ".pub").read_bytes()
    card = folder / "card.img"
    subprocess.run(["mkfs.fat", "-C", "-F", "16", card, "16384"], check=True)
    with PyFatFS(str(card)) as fs:
        fs.makedirs("/etc/ssh")
        fs.makedirs("/root/.ssh")
        fs.writebytes("/etc/ssh/sshd_config", b"# root key only\r\nPort 22\r\n"
                      b"PermitRootLogin prohibit-password\nPasswordAuthentication yes\n"
                      b"PubkeyAuthentication yes\nAuthorizedKeysFile .ssh/authorized_keys\nMaxAuthTries 6\n")
        fs.writebytes("/root/.ssh/authorized_keys", b"# test\n" + b"x"*600 + b"\n" + public.rstrip())
    server = EmulatorSSH(port=0, state=folder/"ssh", build="build-pan-test", card_image=card)
    vita = proc = None
    try:
        vita = server.boot()
        now = 0
        def step():
            nonlocal now
            now += 8
            server.step(vita, now)
            time.sleep(.001)
        while now < 15000 and not vita.cpu.mem_read(vita.addr["online"],1)[0]:
            step()
        assert now < 15000
        proc = subprocess.Popen(["ssh", "-F", str(server.config), "-tt", "-oBatchMode=yes",
                                 "-oIdentitiesOnly=yes", "-oIdentityAgent=none", "-oPubkeyAuthentication=yes",
                                 "-oPreferredAuthentications=publickey", "-i", str(identity), "pios-emulator"],
                                stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        os.set_blocking(proc.stdout.fileno(), False)
        reply = b""
        sent = False
        while now < 70000 and proc.poll() is None:
            step()
            reply += proc.stdout.read() or b""
            if not sent and b"$" in reply:
                proc.stdin.write(b"service sshd status\r")
                proc.stdin.flush()
                sent = True
            if b"keys 1 pass 0" in reply:
                print("OpenSSH Ed25519 login OK, root password disabled", flush=True)
                break
        else:
            raise AssertionError(reply[-300:])
        args = proc.args.copy()
        proc.terminate()
        proc.wait(timeout=5)
        args[3:4] = ["-oLogLevel=ERROR", "-E", str(folder / "ssh.log")]
        data = bytes(range(256)) * 20
        for mode, command, payload, expected, status in [
            ("-T", "exit 37", b"", b"", 37),
            ("-T", "cat | cat", data, data, 0),
            ("-T", "missingcmd", b"", b"", 127),
            ("-T", "echo done", b"", b"done\n", 0),
            ("-tt", "echo tty", b"", b"tty\r\n", 0),
        ]:
            proc = subprocess.Popen(args[:3] + [mode] + args[3:] + [command], stdin=subprocess.PIPE,
                                    stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            proc.stdin.write(payload)
            proc.stdin.close()
            deadline = now + 75000
            while proc.poll() is None and now < deadline:
                step()
            assert proc.poll() == status, (command, proc.poll(),
                                           (folder / "ssh.log").read_text()[-600:])
            out, err = proc.stdout.read(), proc.stderr.read()
            assert out == expected, (command, len(out), out[:80], err[:80])
            assert (err.rstrip() == b"missingcmd: command not found" if status == 127 else not err), err[:200]
            print("SSH exec OK", command, flush=True)
    finally:
        if proc is not None and proc.poll() is None:
            proc.terminate()
            proc.wait(timeout=5)
        if vita is not None:
            vita.close()
        server.close()


with tempfile.TemporaryDirectory() as tmp:
    check_config(Path(tmp))
    run(Path(tmp))
