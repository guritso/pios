"""Local client endpoint for one running PiOS emulator per Linux user."""
import os
import socket

from term_sessions import Terminals, same_user

ADDRESS = f"\0pios-emulator-v6-{os.getuid()}"


class Console:
    def __init__(self):
        self.server = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        self.server.bind(ADDRESS)
        self.server.listen(8)
        self.server.setblocking(False)
        self.terminals = Terminals(self.server)
        self.vita = None

    def poll(self, vita):
        if self.vita is not vita:
            self.terminals.clear()
            self.vita = vita
        self.terminals.poll(vita.command)
