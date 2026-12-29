"""Construct a RAM-only RX notification probe on the verified 17.47.4 image."""
from hashlib import sha256
from struct import pack, unpack_from


def instrument(iram, psram, blob, publish):
    for data, digest in (
        (iram, "525cd2c31023c6aa863021214db6dd817d6481c033efe7ffe47ffc0fcc0e2866"),
        (psram, "0466fd373a4bc3ccc2bc95462f6d9edf2b2fc8aad52044e25f14d8e418eb5d3e"),
        (blob, "fe9598dd7393a3ba4747a466ff9ec213ec1743702be223625c73ea4f6ee2e2e1"),
        (publish, "43b10f109d0cd0a5e23494dcfe9fa3028ae24271f9010f4f8a315eb1e9ee9e32"),
    ):
        if sha256(data).hexdigest() != digest:
            raise ValueError("Unexpected CM4 counter input")
    if len(blob) != 80 or any(iram[0xe4:0x134]) or unpack_from("<I", iram, 0xa04)[0] != 0x10027139:
        raise ValueError("Unexpected stock layout")
    if psram[0xb4ba:0xb4be] != bytes.fromhex("21f05bf8"):
        raise ValueError("Unexpected RX call site")
    call = bytes.fromhex("01f017fc")
    patched = psram[:0xb4ba] + call + psram[0xb4be:0xccce] + publish[2:] + psram[0xcd02:]
    return iram[:0xe4] + blob + iram[0x134:0xa04] + pack("<I", 0x1003c0c1) + iram[0xa08:], patched
