"""Local OpenSSH endpoint backed by the emulated ARM PAN service."""

import argparse
import fcntl
import os
import secrets
import select
import shutil
import socket
import stat
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def state_dir():
    base = Path(os.environ.get("XDG_RUNTIME_DIR") or Path.home() / ".local/state")
    return base / "pios" / "emulator-ssh"


def connect(config):
    if not config.is_file():
        raise SystemExit("Start the PiOS SSH emulator first: make emulator")
    os.execvp("ssh", ["ssh", "-F", str(config), "pios-emulator"])


class EmulatorSSH:
    def __init__(self, port=0, *, state=None, build=None, card_image=None):
        from pan_card import credentials

        self.state = Path(state) if state else state_dir()
        self.state.mkdir(parents=True, mode=0o700, exist_ok=True)
        info = self.state.lstat()
        if not stat.S_ISDIR(info.st_mode) or info.st_uid != os.getuid() or info.st_mode & 0o077:
            raise PermissionError("Unsafe SSH emulator state directory")
        self.lock = os.open(self.state / "lock", os.O_RDWR | os.O_CREAT | os.O_NOFOLLOW, 0o600)
        try:
            fcntl.flock(self.lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError:
            os.close(self.lock)
            raise RuntimeError("A PiOS SSH emulator is already running") from None
        self.tmp = None
        self.gateway = self.link = None
        self.output = b""
        self.terminal = None
        self.config = self.state / "ssh_config"
        self.port = port
        self.build = Path(build) if build else ROOT / "build-pan-test"
        try:
            self.config.unlink(missing_ok=True)
            self.tmp = tempfile.TemporaryDirectory(dir=self.state)
            folder = Path(self.tmp.name)
            self.card = folder / "sd.img"
            if card_image is None:
                with self.card.open("wb") as stream:
                    stream.truncate(16 << 20)
                subprocess.run(["mkfs.fat", "-F", "16", str(self.card)],
                               stdout=subprocess.DEVNULL, check=True)
            else:
                source = Path(card_image)
                if not source.is_file() or source.stat().st_size != 16 << 20:
                    raise ValueError("Expected a 16 MiB virtual emulator SD image")
                shutil.copyfile(source, self.card)
            self.password = secrets.token_urlsafe(12)
            (folder / "password").write_text(self.password + "\n")
            (folder / "password").chmod(0o600)
            self.askpass = folder / "askpass"
            self.askpass.write_text('#!/bin/sh\nexec cat -- "${0%/*}/password"\n')
            self.askpass.chmod(0o700)
            keys = credentials(self.password)
            if card_image is not None:
                # Rotate only the local SSH credentials on the disposable
                # clone. Never edit or mount the user's source image.
                from pyfatfs.PyFatFS import PyFatFS

                with PyFatFS(str(self.card)) as fs:
                    def fat_name(path, name):
                        matches = [entry for entry in fs.listdir(path) if entry.casefold() == name.casefold()]
                        if len(matches) > 1:
                            raise ValueError("Ambiguous SSH name in virtual SD image")
                        return matches[0] if matches else name

                    from syscfg_schema import MAGIC, READY, RECORDS, ROOT as CONFIG_ROOT
                    def resolved(path):
                        parent="/"
                        for part in path.split("/"):
                            if not fs.isdir(parent): return None
                            parent=parent.rstrip("/")+"/"+fat_name(parent,part)
                        return parent if fs.exists(parent) else None

                    v3 = resolved(CONFIG_ROOT) is not None
                    marker = resolved(READY)
                    if v3 and (not marker or not fs.isfile(marker) or fs.getsize(marker) != len(MAGIC)
                               or fs.readbytes(marker) != MAGIC):
                        raise ValueError("Finish the source card configuration migration first")
                    if any(resolved(RECORDS[k][int(not v3)]) for k in ("host","password","seed","target")):
                        raise ValueError("Conflicting system layouts on source card")
                    # Rotate the throwaway clone only, including its virtual
                    # NAP; no personal host identity or real bond is imported.
                    for key, data in (("host", keys["host.der"]), ("password", keys["ssh.pwd"]),
                                      ("target", b"\x02PiOS2")):
                        parts = RECORDS[key][int(v3)].split("/")
                        folder_path = "/"
                        for part in parts[:-1]:
                            name = fat_name(folder_path, part)
                            folder_path = folder_path.rstrip("/") + "/" + name
                            fs.makedir(folder_path, recreate=True)
                        fs.writebytes(folder_path + "/" + fat_name(folder_path, parts[-1]), data)
            self.record = b"PAN1" + b"\x02PiOS2" + keys["ssh.pwd"] + keys["host.der"]
            if len(self.record) != 179:
                raise RuntimeError("Unexpected emulator credential record")
            pem = subprocess.run(["openssl", "ec", "-inform", "DER", "-pubout"],
                                 input=keys["host.der"], capture_output=True, check=True).stdout
            public = subprocess.run(["ssh-keygen", "-i", "-m", "PKCS8", "-f", "/dev/stdin"], input=pem,
                                    capture_output=True, check=True).stdout
            self.known_hosts = folder / "known_hosts"
            self.known_hosts.write_bytes(b"pios-emulator " + public)
        except BaseException:
            self.close()
            raise

    def open_terminal(self, cols, rows):
        from emulator_terminal import EmbeddedSSH

        if self.terminal:
            self.terminal.close()
        self.terminal = EmbeddedSSH(self.config, self.askpass, cols, rows)

    def close_terminal(self):
        if self.terminal:
            self.terminal.close()
            self.terminal = None

    def stop(self):
        self.close_terminal()
        self.stop_guest()

    def stop_guest(self):
        self.config.unlink(missing_ok=True)
        if self.link:
            self.link.close()
            self.link = None
        self.output = b""
        if self.gateway:
            try:
                self.gateway.wait(timeout=2)
            except subprocess.TimeoutExpired:
                self.gateway.kill()
                self.gateway.wait()
            self.gateway = None

    def close(self):
        if self.lock is None:
            return
        try:
            self.stop()
            if self.tmp:
                self.tmp.cleanup()
                self.tmp = None
        finally:
            os.close(self.lock)
            self.lock = None

    def boot(self):
        from arm import Vita

        self.stop_guest()
        if not self.port:
            with socket.socket(socket.AF_INET) as reservation:
                reservation.bind(("127.0.0.1", 0))
                self.port = reservation.getsockname()[1]
        vita = Vita(sd_path=self.card, auto_tmp=True, build=self.build, block_clock=True)
        from diagnostics import LOGGER
        LOGGER.info("emulator ARM clock: %s", "native C" if vita.native_clock else "Python block")
        try:
            vita.cpu.mem_write(vita.buffer, os.urandom(32) + self.record)
            if vita.call("loop_start", vita.buffer):
                raise RuntimeError("Could not start the guest SSH service")
            self.link, guest = socket.socketpair(type=socket.SOCK_SEQPACKET)
            with guest:
                self.gateway = subprocess.Popen(
                    [str(self.build / "gateway"), str(self.port), "--ready"],
                    stdin=guest, stdout=subprocess.PIPE,
                )
            if not select.select([self.gateway.stdout], [], [], 3)[0] or \
                    self.gateway.stdout.readline() != b"READY\n":
                raise RuntimeError(f"Could not bind emulator SSH to 127.0.0.1:{self.port}")
            self.gateway.stdout.close()
            self.link.setblocking(False)
            with tempfile.NamedTemporaryFile(mode="w", dir=self.state, delete=False) as out:
                pending = Path(out.name)
                out.write(f"""Host pios-emulator
    HostName 127.0.0.1
    Port {self.port}
    User root
    HostKeyAlias pios-emulator
    UserKnownHostsFile "{self.known_hosts}"
    GlobalKnownHostsFile /dev/null
    StrictHostKeyChecking yes
    PreferredAuthentications password
    PubkeyAuthentication no
""")
            try:
                pending.replace(self.config)
            finally:
                pending.unlink(missing_ok=True)
            return vita
        except BaseException:
            vita.close()
            self.stop_guest()
            raise

    def step(self, vita, now):
        if not self.link or self.gateway.poll() is not None:
            raise RuntimeError("Emulator SSH gateway stopped")
        # A fixed frame budget keeps local keypad/LCD work responsive.
        for _ in range(8):
            if self.output:
                try:
                    self.link.send(self.output)
                except BlockingIOError:
                    return
                self.output = b""
            try:
                received = self.link.recv(1600)
                if not received:
                    raise RuntimeError("Emulator SSH gateway disconnected")
            except BlockingIOError:
                received = b""
            if received:
                vita.cpu.mem_write(vita.buffer, received)
            vita.call("schedule", now)
            size = vita.call("loop_io", vita.buffer, len(received), instruction_limit=120_000_000)
            if not 0 <= size <= 1600:
                raise RuntimeError("Invalid emulated Ethernet frame size")
            if size:
                self.output = bytes(vita.cpu.mem_read(vita.buffer, size))
            elif not received:
                break


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--connect", action="store_true", required=True)
    parser.parse_args()
    connect(state_dir() / "ssh_config")


if __name__ == "__main__":
    main()
