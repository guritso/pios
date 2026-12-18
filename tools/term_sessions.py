"""Per-socket ARM terminals. Only this broker can put a tty route on the wire."""
import errno
import os
import re
import selectors
import socket
import struct
import time
from dataclasses import dataclass

from tty_wire import command_allowed

OPEN = b'@open-tty/1'
CLOSE = b'@close-tty/1'
OPENED = re.compile(r'tty ([0-9a-f]{8})\Z')
ROUTED = re.compile(r'@s[0-9a-f]{8}:.{1,111}\Z', re.ASCII)


def same_user(peer):
    _, uid, _ = struct.unpack('3i', peer.getsockopt(socket.SOL_SOCKET, socket.SO_PEERCRED, 12))
    return uid == os.getuid()


@dataclass
class Client:
    deadline: float
    sid: str = ''


class Terminals:
    """Single owner of the authenticated link. Peer I/O is always nonblocking."""
    def __init__(self, listener):
        self.listener = listener
        self.peers = {}
        self.benchmark = None
        # poll(2) supports any open descriptor; unlike select(2) its range
        # does not depend on the descriptor's numeric value.
        self.io = selectors.PollSelector()
        self.io.register(listener, selectors.EVENT_READ)
        self.retry_at = None

    def clear(self):
        # Link lost or guest replaced: never reuse a route on the next guest.
        for peer in self.peers:
            self.io.unregister(peer)
            peer.close()
        self.peers.clear()

    def drop(self, sock, request):
        client = self.peers.pop(sock)
        self.io.unregister(sock)
        sock.close()
        if client.sid:
            request(f'@s{client.sid}:@close')

    def accept(self):
        try:
            sock, _ = self.listener.accept()
        except (BlockingIOError, ConnectionAbortedError):
            return
        except OSError as error:
            if error.errno not in (errno.EMFILE, errno.ENFILE, errno.ENOBUFS, errno.ENOMEM):
                raise
            # Keep serving established peers and let new clients wait in the
            # listen queue until the host has room again. Don't busy-poll.
            self.io.unregister(self.listener)
            self.retry_at = time.monotonic() + 0.25
            return
        try:
            sock.setblocking(False)
            if not same_user(sock):
                sock.close()
                return
            self.io.register(sock, selectors.EVENT_READ)
        except OSError:
            sock.close()
            return
        self.peers[sock] = Client(time.monotonic() + 2)

    def read(self, sock, request, submit):
        client = self.peers[sock]
        try:
            raw = sock.recv(512)
        except BlockingIOError:
            return
        except OSError:
            raw = b''
        if not raw:
            self.drop(sock, request)
            return
        if raw.startswith(b"@btbench ") and not client.sid and self.benchmark:
            self.finish(sock, raw, self.benchmark(raw[9:]), request)
            return
        if raw == OPEN and not client.sid:
            command = '@open'
        elif raw == CLOSE and client.sid:
            command = f'@s{client.sid}:@close'
        elif (0 < len(raw) <= 111 and raw.isascii() and raw.decode().isprintable()
              and command_allowed(raw.decode())):
            command = raw.decode()
            if client.sid:
                command = f'@s{client.sid}:{command}'
        else:
            self.finish(sock, raw, 'EINVAL', request)
            return
        submit(command, lambda reply: self.finish(sock, raw, reply, request))

    def finish(self, sock, raw, reply, request):
        client = self.peers[sock]
        keep = bool(client.sid)
        if raw == OPEN and not client.sid:
            match = OPENED.fullmatch(reply)
            if match:
                client.sid = match[1]
                keep = True
        elif raw == CLOSE and client.sid:
            client.sid = ''
            keep = False
        elif reply == 'ENOTCONN: terminal closed':
            keep = False
        packet = (reply + '\n').encode()
        try:
            if sock.send(packet) != len(packet):
                keep = False
        except OSError:
            keep = False
        if not keep:
            self.drop(sock, request)

    def poll(self, request, timeout=0, *, batch=None, batch_limit=1, work=()):
        pending = []

        def flush():
            if not pending:
                return
            # Drain all replies before callbacks can issue a cleanup request.
            replies = batch([cmd for cmd, _ in pending])
            for (_, finish), reply in zip(pending, replies, strict=True):
                if finish is not None:
                    finish(reply)
            pending.clear()

        def submit(command, finish):
            if batch is None:
                finish(request(command))
                return
            pending.append((command, finish))
            if len(pending) == batch_limit:
                flush()

        # At most one packet per ready client per pass; idle clients do not
        # delay net/package pumping, and a slow reader loses just its own tty.
        if self.retry_at is not None:
            remaining = self.retry_at - time.monotonic()
            if remaining <= 0:
                self.io.register(self.listener, selectors.EVENT_READ)
                self.retry_at = None
            elif timeout is None or timeout > remaining:
                timeout = remaining
        for command, finish in work:
            submit(command, finish)
        for key, _ in self.io.select(timeout):
            peer = key.fileobj
            if peer is self.listener:
                self.accept()
            else:
                self.read(peer, request, submit)
        flush()
        now = time.monotonic()
        for peer in [p for p, client in self.peers.items() if not client.sid and now >= client.deadline]:
            self.drop(peer, request)
