"""Compare genuinely authenticated OpenSSH sessions with a running ARM game."""
import hashlib
import os
from pathlib import Path
import statistics
import subprocess
import sys
import tempfile
import time

from pyfatfs.PyFatFS import PyFatFS

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from emulator_ssh import EmulatorSSH


def prepare(folder):
    card = folder / "source.img"
    subprocess.run(["mkfs.fat", "-C", "-F", "16", card, "16384"],
                   check=True, capture_output=True)
    identity = folder / "id_ed25519"
    subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-f", identity], check=True)
    with PyFatFS(str(card)) as fs:
        fs.writebytes("/torus.elf", (ROOT / "build/torus.elf").read_bytes())
        fs.makedirs("/root/.ssh")
        fs.writebytes("/root/.ssh/authorized_keys", Path(str(identity) + ".pub").read_bytes())
    return card, identity


def measure(build, folder, card, identity, use_game):
    now = time.monotonic
    children = []
    frames = []
    server = EmulatorSSH(state=folder / "ssh", build=build, card_image=card)
    v = server.boot()
    start = now()

    def read(name):
        return int.from_bytes(v.cpu.mem_read(v.addr[name], 4), "little")

    def step():
        t = now()
        old = v.frames
        server.step(v, int((t - start) * 1000))
        if v.frames != old:
            frames.append(now())
        # Same 50 Hz cadence as the actual Pygame worker.
        time.sleep(max(0, t + .020 - now()))

    def wait(fn, label, limit=150):
        end = now() + limit
        while now() < end:
            if fn():
                return
            step()
        raise RuntimeError("timed out: " + label)

    def idle(seconds):
        end = now() + seconds
        wait(lambda: now() >= end, "game was not advancing")

    def phase(count):
        previous = len(frames)
        sent = now()
        ps = []
        for i in range(count):
            argv = ["ssh", "-F", str(server.config), "-oBatchMode=yes",
                    "-oPubkeyAuthentication=yes", "-oIdentitiesOnly=yes",
                    "-oPreferredAuthentications=publickey", "-i", str(identity),
                    "-T", "pios-emulator", f"echo login-{i}"]
            p = subprocess.Popen(argv, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                 stderr=subprocess.PIPE)
            ps.append(p)
            children.append(p)
        complete = {}
        def all_done():
            for i, p in enumerate(ps):
                if i not in complete and p.poll() is not None:
                    complete[i] = now()-sent
                    assert p.returncode == 0, p.stderr.read()
                    assert p.stdout.read() == f"login-{i}\n".encode()
            return len(complete) == len(ps)
        wait(all_done, f"{count} OpenSSH sessions")
        last = now()
        idle(.5)
        if not use_game:
            print(f"{count} connection(s), idle LCD: " + " ".join(
                f"{i}={complete[i]:.3f}s" for i in range(count)), flush=True)
            return
        new = [f for f in frames[previous-1:] if f <= last]
        # Include the closing-edge interval only until completion, not slow
        # shell/network cleanup after the reported connection.
        gaps = [b-a for a,b in zip(new,new[1:])] + [last-new[-1]]
        print(f"{count} connection(s): " + " ".join(f"{i}={complete[i]:.3f}s" for i in range(count)) +
              f"; {len(new)-1} LCD presents, median gap {statistics.median(gaps)*1000:.0f}ms, "
              f"max gap {max(gaps)*1000:.0f}ms", flush=True)

    try:
        print(build, hashlib.sha256((build/"pios.bin").read_bytes()).hexdigest(), flush=True)
        wait(lambda: read("online"), "DHCP", limit=30)
        if use_game:
            v.cpu.mem_write(v.buffer, b"DISPLAY=:0 /sd/torus.elf\0")
            v.call("shell_service", 0, v.buffer, v.buffer+256)
            wait(lambda: read("fb_owner") and len(frames) >= 25, "Torus", limit=20)
            print(f"baseline {statistics.median([b-a for a,b in zip(frames[-12:],frames[-11:])])*1000:.0f}ms",
                  flush=True)
        owner = read("fb_owner")
        phase(1)
        phase(2)
        assert read("fb_owner") == owner
    finally:
        for p in children:
            if p.poll() is None:
                p.kill()
                p.wait()
        v.close()
        server.close()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="pios-ssh-latency-") as tmp:
        folder = Path(tmp)
        card, identity = prepare(folder)
        for i, arg in enumerate(sys.argv[1:]):
            instance = folder / str(i)
            instance.mkdir()
            measure(Path(arg).resolve(), instance, card, identity, not os.getenv("PIOS_LATENCY_IDLE"))
