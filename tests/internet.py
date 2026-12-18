"""Opt-in integration check. Performs HTTPS and ICMP through the host."""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita
from bridge import fetch, wire_reply
from tty_wire import foreground_id, foreground_output

vita = Vita()
for cmd, expected in (("get example", "<html"), ("ping 127.0.0.1", "linux icmp: ok")):
    ticket = foreground_id(vita.command(cmd))
    current, name = vita.command("@poll").split()
    assert current == ticket
    body = fetch(name)
    assert vita.command(wire_reply(ticket, body)) == "OK"
    result = foreground_output(vita.command("@wait " + ticket))
    assert expected in result.lower(), result
    print(f"{cmd} -> Linux -> AEAD -> ARM request {ticket}: OK")
