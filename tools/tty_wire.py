"""Transport control for an ARM foreground command, not network ticket ownership."""
import re

PENDING = "pending"
STARTED = re.compile(r"\x1equeued ([0-9a-f]{8})\Z")
CONTROL = re.compile(r"@(?:(?:wait|intr|stop|pty) [0-9a-f]{8}|io(?:[0-9a-f]{2}){0,54})\Z")


def command_allowed(text):
    return text == "@drain" or not text.startswith("@") or CONTROL.fullmatch(text) is not None


def foreground_id(reply):
    match = STARTED.fullmatch(reply)
    return match[1] if match else None


def pending_status(reply):
    """Return None on completion, or an optional status for a live job."""
    if reply == PENDING:
        return ""
    if reply.startswith(PENDING + "\n"):
        return reply[len(PENDING) + 1:]
    return None


def foreground_output(reply):
    return reply.removeprefix("done\n")
