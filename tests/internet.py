"""Opt-in integration check. Performs one real HTTPS GET through the host."""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita
from bridge import fetch

vita = Vita()
print(vita.command("get example"))
name = vita.command("@poll")
assert name == "example"
body = fetch(name)
assert "<html" in body.lower(), body
assert vita.command("@data " + body) == "OK"
assert vita.command("cat /tmp/http") == body
print("HTTPS -> Linux -> AEAD -> ARM -> /tmp/http OK")

assert vita.command("ping 127.0.0.1") == "queued: ping status"
assert vita.command("@data " + fetch(vita.command("@poll"))) == "OK"
assert "Linux ICMP: OK" in vita.command("ping status")
print("ICMP Linux loopback -> ARM OK")
