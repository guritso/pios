"""Real pkg upgrade over an ARM/OpenSSH PTY and a disposable signed PAN repo.

From the repository root after building the fixtures:
  make pan-test-build build/hello.elf build/pkg.elf
  uv run --no-project --with unicorn --with pynacl python -B tests/pkg_upgrade.py
PIOS_ARM_BUILD can select another PAN test build of this kernel release.
Both incoming manager generations are freshly built from the real standalone CLI.
"""
import ctypes
import os
import struct
import subprocess
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from emulator_ssh import EmulatorSSH
from packages import digest
from pkg_fixture import RESIDENT, FIRST, SECOND, compiled_manager


def versioned(data, old, new):
    old_record = ("PIOSV:" + old).encode().ljust(16, b"\0")
    new_record = ("PIOSV:" + new).encode().ljust(16, b"\0")
    assert len(new_record) == 16 and data.count(old_record) == 1
    return data.replace(old_record, new_record)


class Repository:
    def __init__(self, folder):
        lib = folder / "sign.so"
        subprocess.run(["cc", "-shared", "-fPIC", "crypto/monocypher.c", "-o", lib], check=True)
        self.signer = ctypes.CDLL(str(lib))
        self.key = ctypes.create_string_buffer(64)
        self.public = ctypes.create_string_buffer(32)
        self.signer.crypto_eddsa_key_pair(
            self.key, self.public, ctypes.create_string_buffer(bytes(range(32)))
        )
        self.index = b""
        self.objects = {}
        self.requests = []

    def publish(self, serial, apps):
        raw = struct.pack("<8sII", b"PIOSIDX2", serial, len(apps))
        paths = {}
        for name, (version, data) in sorted(apps.items()):
            h = digest(data)
            obj = paths[name] = "/pool/" + h + (".pab" if name == "kernel" else ".elf")
            self.objects[obj] = data
            raw += struct.pack(
                "<61s10sxI32s4x", name.encode(), version.encode(), len(data), bytes.fromhex(h)
            )
        sig = ctypes.create_string_buffer(64)
        self.signer.crypto_eddsa_sign(sig, self.key, raw, len(raw))
        self.index = raw + sig.raw
        return paths

    def handler(self):
        repo = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *_):
                pass

            def do_GET(self):
                repo.requests.append(self.path)
                data = repo.index if self.path == "/index.bin" else repo.objects.get(self.path)
                if data is None:
                    self.send_error(404)
                    return
                self.send_response(200)
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)

        return Handler


class Terminal:
    def __init__(self, vita, server):
        self.vita = vita
        self.server = server
        self.now = 0

    def step(self):
        self.now += 8
        self.server.step(self.vita, self.now)
        time.sleep(0.001)

    def settle_dhcp(self):
        for _ in range(1800):
            self.step()
            if self.vita.cpu.mem_read(self.vita.addr["online"], 1)[0]:
                return
        raise AssertionError("PAN test NIC did not obtain a DHCP lease")

    def prompt(self):
        output = bytearray()
        for _ in range(6500):
            self.step()
            output.extend(self.ssh.stdout.read() or b"")
            for prompt in (b"~ $ ", b"~ \x1b[31m$\x1b[0m "):
                if output.endswith(prompt):
                    return output[:-len(prompt)].decode(errors="replace").replace("\r", "")
            if self.ssh.poll() is not None:
                break
        raise AssertionError(("SSH prompt timeout", self.ssh.poll(), bytes(output[-4096:])))

    def command(self, line):
        self.ssh.stdin.write(line.encode() + b"\r")
        self.ssh.stdin.flush()
        return self.prompt()


def verify(terminal, repo, initial, hello, newer_manager):
    cmd = terminal.command
    assert f"\npkg {RESIDENT}\n" in cmd("pkg -V"), "use an ARM image with the resident manager"
    assert f"\npkg {RESIDENT}\n" in cmd("pkg -Q pkg")
    installed = cmd("pkg -Sy pkg")
    assert f"updated /bin/pkg {RESIDENT} -> {FIRST}" in installed, installed
    assert f"\npkg {FIRST}\n" in cmd("pkg -V")
    assert f"\npkg {FIRST}\n" in cmd("pkg -Q pkg")
    for name, (version, _) in initial.items():
        if name == "pkg":
            continue
        log = cmd("pkg -S " + name)
        assert f"Installing {name}" in log and f"installed /bin/{name} {version}" in log, log
    print(f"ARM SSH: installed pkg {FIRST} and baseline packages with version logs", flush=True)

    late = next(name for name in initial if name.startswith("zz-"))
    lower = next(name for name in initial if name.startswith("lower-"))
    equal = next(name for name in initial if name.startswith("equal-"))
    assert "next=+" in cmd("pkg -Q"), "installed fixture should require paging"

    def app(name, version):
        return version, versioned(hello, "1.0.0", version) + name.encode()

    # Keep a valid newer catalog cached before rejecting a refresh. Otherwise
    # a broken -Syu which upgrades the cached catalog would pass by accident.
    new = {
        "alpha": app("alpha", "1.10.0"),
        equal: app("equal-different-object", "2.0.0"),
        lower: app(lower, "1.0.0"),
        "notinstalled": app("notinstalled", "9.0.0"),
        "pkg": (SECOND, newer_manager),
        late: app(late, "10.0.0"),
    }
    paths = repo.publish(2, new)
    assert "catalog synchronized" in cmd("pkg -Sy")
    page = cmd("pkg -Sl 2")
    assert lower + "@1.0.0" in page and "next=3" in page, page
    valid = repo.index
    repo.index = valid[:-1] + bytes([valid[-1] ^ 1])
    repo.requests.clear()
    failed = cmd("pkg -Syu")
    assert "EACCES" in failed and "updated /bin/" not in failed, failed
    assert repo.requests == ["/index.bin"], repo.requests

    def versions(expected):
        for name, version in expected.items():
            log = cmd("pkg -Q " + name)
            assert f"\n{name} {version}\n" in log, log

    versions({name: version for name, (version, _) in initial.items()})
    print("ARM SSH: invalid refresh left even the newer cached packages untouched", flush=True)
    repo.index = valid
    repo.requests.clear()
    log = cmd("pkg -Syu")
    for name, old, new_version in (("alpha", "1.9.0", "1.10.0"), (late, "2.0.0", "10.0.0"),
                                   ("pkg", FIRST, SECOND)):
        assert f"updated /bin/{name} {old} -> {new_version}" in log, log
    assert "Updated: 3, failed: 0" in log, log
    assert repo.requests == ["/index.bin", paths["alpha"], paths[late], paths["pkg"]], repo.requests
    versions({"alpha": "1.10.0", late: "10.0.0", equal: "2.0.0",
              lower: "2.0.0", "retired": "1.1.0", "pkg": SECOND})
    assert "\nENOENT\n" in cmd("pkg -Q notinstalled")
    assert f"\npkg {SECOND}\n" in cmd("pkg -V")
    repo.requests.clear()
    log = cmd("pkg -Syu")
    assert "Nothing to update" in log and repo.requests == ["/index.bin"], (log, repo.requests)


    # A RAM-only build must reject NOR updates before fetching the payload.
    repo.publish(3, {"kernel": ("9.0.0", bytes(120))})
    repo.requests.clear()
    log = cmd("pkg -Syu")
    assert "Kernel:" in log and "failed: 1" in log, log
    assert repo.requests == ["/index.bin"], repo.requests


def run(folder):
    hello = Path("build/hello.elf").read_bytes()
    manager = compiled_manager(FIRST)
    newer_manager = compiled_manager(SECOND)
    assert manager != newer_manager
    initial_versions = {
        "alpha": "1.9.0", "equal-" + "e" * 48: "2.0.0", "lower-" + "d" * 48: "2.0.0",
        "retired": "1.1.0", "zz-" + "z" * 48: "2.0.0",
    }
    initial = {"pkg": (FIRST, manager)}
    for name, version in initial_versions.items():
        initial[name] = version, versioned(hello, "1.0.0", version) + name.encode()
    repo = Repository(folder)
    repo.publish(1, initial)
    server = EmulatorSSH(state=folder / "ssh", build=os.getenv("PIOS_ARM_BUILD", "build-pan-test"))
    vita = None
    try:
        vita = server.boot()
        with ThreadingHTTPServer(("127.0.0.1", 0), repo.handler()) as http:
            threading.Thread(target=http.serve_forever, daemon=True).start()
            try:
                base = f"http://10.0.2.2:{http.server_port}".encode()
                vita.cpu.mem_write(vita.addr["repo_source"], struct.pack("<81s32s3xI", base, repo.public.raw, 1))
                terminal = Terminal(vita, server)
                terminal.settle_dhcp()
                ssh_args = ["ssh", "-F", str(server.config), "-tt", "pios-emulator"]
                env = dict(os.environ, SSH_ASKPASS=str(server.askpass), SSH_ASKPASS_REQUIRE="force", DISPLAY=":0")
                with subprocess.Popen(ssh_args, env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                      start_new_session=True) as ssh:
                    try:
                        terminal.ssh = ssh
                        os.set_blocking(ssh.stdout.fileno(), False)
                        terminal.prompt()
                        verify(terminal, repo, initial, hello, newer_manager)
                    finally:
                        if ssh.poll() is None:
                            ssh.terminate()
                            ssh.wait(timeout=5)
            finally:
                http.shutdown()
    finally:
        if vita:
            vita.close()
        server.close()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as folder:
        run(Path(folder))
    print("ARM SSH pkg -Syu: signed refresh, version logs, pagination, selective upgrades, and self-update OK")
