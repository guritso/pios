"""Local client endpoint for one running PiOS emulator per Linux user."""

import os
import socket
import struct
import time

ADDRESS = f"\0pios-emulator-v6-{os.getuid()}"


def same_user(peer):
    _, uid, _ = struct.unpack(
        "3i", peer.getsockopt(socket.SOL_SOCKET, socket.SO_PEERCRED, 12)
    )
    return uid == os.getuid()


class Console:
    def __init__(self):
        self.server = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        self.server.bind(ADDRESS)
        self.server.listen(4)
        self.server.setblocking(False)
        self.clients = {}

    def poll(self, vita):
        # Never wait on a client while the ARM machine is running.
        try:
            client, _ = self.server.accept()
        except BlockingIOError:
            pass
        else:
            if same_user(client) and len(self.clients) < 8:
                client.setblocking(False)
                self.clients[client] = time.monotonic() + 2
            else:
                client.close()
        for peer, limit in list(self.clients.items()):
            try:
                data = peer.recv(112)
                if (
                    not data
                    or not data.isascii()
                    or not data.decode().isprintable()
                    or data.startswith(b"@")
                    or len(data) > 111
                ):
                    reply = "EINVAL"
                else:
                    reply = vita.command(data.decode())
                peer.send((reply + "\n").encode())
            except BlockingIOError:
                if time.monotonic() < limit:
                    continue
            except OSError:
                pass
            peer.close()
            del self.clients[peer]
            break
