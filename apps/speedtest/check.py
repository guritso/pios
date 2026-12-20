"""ARM integration check in isolation. Simulated time must never be benchmarked."""
import os
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor

from arm import Vita
from bridge import LinkPump
from tty_wire import foreground_id


class Link:
    def __init__(self, vita):
        self.vita = vita

    def send(self, packet):
        v = self.vita
        v.cpu.mem_write(v.buffer, packet)
        v.call("remote_enqueue", v.buffer, len(packet))
        return len(packet)

    def recv(self, size):
        for _ in range(32):
            self.vita.reply = b""
            self.vita.call("remoted")
            if self.vita.reply:
                return self.vita.reply
        raise TimeoutError("no authenticated ACK")


def check(pool):
    v = Vita(build="build-legacy")
    link = Link(v)
    pump = LinkPump(pool)
    pump.packages.chunk = 448
    pump.packages.credit = 12
    pump.packages.pipeline = True
    ticks = 0

    def run(command):
        nonlocal ticks
        output = v.command(command)
        ticket = foreground_id(output)
        if not ticket:
            return output
        chunks = []
        for _ in range(500):
            ticks += 10
            v.call("schedule", ticks)
            work = pump.plan(12)
            replies = v.session.batch(link, [cmd for cmd, _ in work], 12)
            for (_, callback), reply in zip(work, replies, strict=True):
                if callback:
                    callback(reply)
            result = v.command("@wait " + ticket)
            if result.startswith("done\n"):
                return "".join(chunks) + result[5:]
            if result.startswith("pending\n\x1elog "):
                chunks.append(result.split("log ", 1)[1])
            if not result.startswith("pending"):
                raise AssertionError(result)
            time.sleep(.003)
        raise TimeoutError(command)

    assert run("pkg install speedtest") == "installed /bin/speedtest"
    assert run("speedtest --version") == "speedtest 1.2.0"
    assert "Usage" in run("speedtest -h")
    assert "12 replies" in run("speedtest catalog")
    assert "12 replies, 960 B" in run("speedtest echo")
    for _ in range(2):
        output = run("speedtest")
        assert "Download 100%" in output, repr(output)
        assert run("linkdata -V") == "linkdata 1.0.0"
        assert "Usage" in run("linkdata --help")
        assert "Pattern OK" in run("linkdata")
    print("ARM download, update, calibration data, catalog and echo OK")


with tempfile.TemporaryDirectory() as folder, ThreadPoolExecutor(4) as pool:
    os.environ["PIOS_APP_CATALOG"] = folder
    import publish
    check(pool)
