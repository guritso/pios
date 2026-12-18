"""Measure an authenticated stream from Arch to the VITA without storage."""
import argparse
import os
import socket
import time
from pathlib import Path

from term_sessions import same_user


def stream(session, link, window, chunk, count, step=0):
    # Vary every byte, pre-generate outside the timed interval. The HCI link
    # is ordered. The VITA verifies each AEAD tag and the contiguous offset.
    data = os.urandom(count)
    frames, checks = [], []
    step = step or max(1, window // 2)
    for offset in range(0, count, chunk):
        stop = min(offset + chunk, count)
        ack = stop == count or (len(frames) + 1) % step == 0
        if ack:
            checks.append((len(frames), stop))
        frames.append(bytes([2 + ack]) + offset.to_bytes(4, "little") + bytes(2) + data[offset:stop])
    start = time.monotonic_ns()
    replies = session.batch(link, frames, window)
    elapsed = time.monotonic_ns() - start
    for index, stop in checks:
        token, received, cost = replies[index].split()
        if token != "rx" or int(received) != stop:
            return f"ERROR bytes={received} expected={stop}"
    return (f"bytes={count} window={window} payload={chunk} ack={step} elapsed_ms={elapsed / 1e6:.2f} "
            f"B/s={count * 1000000000 // elapsed} decrypt_ms={cost}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--window", type=int, default=16)
    parser.add_argument("--payload", type=int, default=448)
    parser.add_argument("--bytes", type=int, default=32768)
    parser.add_argument("--ack", type=int, default=0, help="packets per cumulative ACK (default half window)")
    parser.add_argument("--apply", action="store_true", help="use tested window and payload on this connection")
    parser.add_argument("--info", action="store_true")
    args = parser.parse_args()
    command = "info" if args.info else f"{args.window} {args.payload} {args.bytes} {args.ack}"
    if args.apply:
        if args.info or args.ack:
            parser.error("--apply requires the default cumulative ACK policy")
        command = "apply " + command
    with socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as peer:
        peer.settimeout(15)
        peer.connect(str(Path.home() / ".local/state/pios/console.sock"))
        if not same_user(peer):
            raise RuntimeError("unexpected bridge user")
        peer.sendall(b"@btbench " + command.encode("ascii"))
        reply = peer.recv(512).decode("ascii").strip()
        if not reply.startswith(("bytes=", "mtu=")):
            raise SystemExit(reply or "link lost")
        print(reply)


if __name__ == "__main__":
    main()
