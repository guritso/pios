"""Keep the real ARM LCD live during stock OpenSSH auth and stop safely."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

from pyfatfs.PyFatFS import PyFatFS

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from emulator_ssh import EmulatorSSH


def run(folder):
    card = folder / "source.img"
    subprocess.run(["mkfs.fat", "-C", "-F", "16", card, "16384"],
                   check=True, capture_output=True)
    identity = folder / "id_ed25519"
    subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-f", identity],
                   check=True)
    payload = b"PiOS SFTP and SSH scheduler fixture\n" * 96
    with PyFatFS(str(card)) as fs:
        fs.writebytes("/torus.elf", (ROOT / "build/torus.elf").read_bytes())
        fs.writebytes("/sample.txt", payload)
        fs.makedirs("/root/.ssh")
        fs.writebytes("/root/.ssh/authorized_keys", Path(str(identity) + ".pub").read_bytes())

    server = EmulatorSSH(state=folder / "ssh", build=os.environ.get("PIOS_SSH_SLICE_BUILD"),
                         card_image=card)
    children = []
    v = server.boot()
    now = 0
    frames = []
    # A previous 8 KiB SSH worker stack overflowed into the local Fn
    # binding during AES-GCM. Track both the binding and worker high-water
    # during actual OpenSSH handshakes, not just an isolated crypto call.
    from unicorn import UC_HOOK_CODE
    from unicorn.arm_const import UC_ARM_REG_R0
    aux=v.addr["local_aux"]
    bottom=v.addr["ssh_work_stack"]
    top=bottom+32768
    low=[top]
    def sample_stack(cpu,pc,size,user):
        # IRQ trapframe stores the interrupted SYS-mode SP at offset 52.
        tf=cpu.reg_read(UC_ARM_REG_R0)
        sp=int.from_bytes(cpu.mem_read(tf+52,4),"little")
        if bottom <= sp <= top: low[0]=min(low[0],sp)
    trap=v.addr["trap_dispatch"]
    v.cpu.hook_add(UC_HOOK_CODE,sample_stack,None,trap,trap)
    def binding_ok():
        return bytes(v.cpu.mem_read(aux,16)).startswith(b"/bin/screenshot")

    begin, end = (v.addr[name] for name in ("__ssh_slice_begin", "__ssh_slice_end"))
    for name in ("wc_ecc_shared_secret", "wc_ecc_sign_hash", "wc_PBKDF2"):
        assert begin <= v.addr[name] < end, name
    for name in ("malloc", "free", "pan_entropy", "trap_dispatch"):
        assert not begin <= v.addr[name] < end, name

    def read(name):
        return int.from_bytes(v.cpu.mem_read(v.addr[name], 4), "little")

    def step():
        nonlocal now
        now += 3
        before = v.frames
        server.step(v, now)
        if v.frames != before:
            frames.append(now)
        # Yield to libslirp and the real OpenSSH process; the guest's timer is
        # simulated, so this timeout is always measured on the host.
        time.sleep(.001)

    def wait(condition, reason, timeout=120):
        until = time.monotonic() + timeout
        while time.monotonic() < until:
            if condition():
                return
            step()
        raise AssertionError(reason)

    def local(line):
        v.cpu.mem_write(v.buffer, line.encode() + b"\0")
        v.call("shell_service", 0, v.buffer, v.buffer + 256)
        return bytes(v.cpu.mem_read(v.buffer + 256, 208)).split(b"\0")[0]

    def launch(*args, batch=None):
        env = dict(os.environ, SSH_ASKPASS=str(server.askpass),
                   SSH_ASKPASS_REQUIRE="force", DISPLAY=":0")
        child = subprocess.Popen(args, stdin=subprocess.DEVNULL if batch is None else subprocess.PIPE,
                                 stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                 env=env, start_new_session=True)
        if batch is not None:
            child.stdin.write(batch)
            child.stdin.close()
        children.append(child)
        return child

    cfg = ("-F", str(server.config))
    key = ("-oBatchMode=yes", "-oPubkeyAuthentication=yes",
           "-oIdentitiesOnly=yes", "-oPreferredAuthentications=publickey",
           "-i", str(identity))
    try:
        wait(lambda: read("online"), "DHCP")
        wait(binding_ok,"local Fn binding registration")
        local("DISPLAY=:0 /sd/torus.elf")
        wait(lambda: read("fb_owner") and len(frames) >= 15, "real Torus display")
        owner = read("fb_owner")
        broken = launch("ssh", *cfg, "-T", "pios-emulator", "echo should-not-run")
        wait(lambda: read("handshake"), "handshake suspended between timeslices")
        # tty1 is legitimately busy with Torus; exercise the service's power
        # callback directly from the host fixture, not through that shell.
        assert v.call("sshd_power", 0) == 1
        assert read("handshake") and read("clients"), "freed a live continuation"
        wait(lambda: broken.poll() is not None and not read("clients"), "stopped socket/worker cleanup")
        assert broken.returncode != 0 and b"should-not-run" not in broken.stdout.read()
        assert not read("handshake") and not read("listener") and read("online")
        assert v.call("sshd_power", 1) == 1
        assert read("listener")
        print("Service stop safely drained a suspended handshake; listener restarted", flush=True)

        before = now
        shell = launch("ssh", *cfg, *key, "-T", "pios-emulator", "echo slice-ready")
        wait(lambda: shell.poll() is not None, "real OpenSSH public-key exec")
        assert shell.returncode == 0 and shell.stdout.read() == b"slice-ready\n", shell.stderr.read()
        during = [t for t in frames if t >= before]
        assert len(during) >= 20, during
        assert max(b - a for a, b in zip(during, during[1:])) <= 60, during
        assert read("fb_owner") == owner
        assert binding_ok(), "SSH corrupted the local Fn binding"
        print(f"Ed25519 OpenSSH exec succeeded with {len(during)} Torus LCD presentations", flush=True)

        dest = folder / "download.txt"
        sftp = launch("sftp", *cfg, "-oBatchMode=no", "-b", "-", "pios-emulator",
                      batch=f"get /sd/sample.txt {dest}\nquit\n".encode())
        wait(lambda: sftp.poll() is not None, "password-authenticated SFTP")
        assert sftp.returncode == 0 and dest.read_bytes() == payload, sftp.stderr.read()
        wait(lambda: not read("clients"), "channel/client cleanup")
        assert read("fb_owner") == owner
        assert binding_ok(), "SSH corrupted the local Fn binding"
        # Demand-paged Torus legitimately pins its executable on SD. First
        # prove SSH/SFTP did not disrupt it, then stop this test process and
        # require the combined volume guard to report no remaining handles.
        # LTO may inline fd_volume_busy into sd_volume_busy.
        busy = "sd_volume_busy" if "sd_volume_busy" in v.addr else "fd_volume_busy"
        assert v.call("proc_kill", owner, 9) == 0  # SIGKILL: disposable fixture
        wait(lambda: not read("fb_owner"), "Torus exit and backing release")
        assert not v.call(busy, 1), "SD left pinned after SFTP and executable exit"
        print("Password SFTP downloaded exact bytes; no retained SD handles", flush=True)
        used=top-low[0]
        assert 0<used<32768-32, used
        print(f"SSH worker sampled stack peak: {used} of 32768 bytes; local binding intact",flush=True)
    finally:
        for child in children:
            if child.poll() is None:
                child.kill()
                child.wait()
        v.close()
        server.close()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="pios-ssh-slice-") as path:
        run(Path(path))
