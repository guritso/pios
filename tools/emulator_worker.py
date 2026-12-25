"""Single owner for the emulated ARM CPU, virtual card and guest SSH network."""

from collections import deque
from dataclasses import dataclass, replace
from threading import Condition, Thread
from time import monotonic

from diagnostics import LOGGER


def preview_rotation(vita):
    """Active quarter-turn of the last submitted physical scanout."""
    addr=getattr(vita,"addr",{}).get("rotation")
    if addr is None:return 1
    r=int.from_bytes(vita.cpu.mem_read(addr,4),"little")
    return r if r in range(4) else 1


@dataclass(frozen=True)
class PreviewFrame:
    generation: int
    number: int = -1
    pixels: bytes = b""
    lines: tuple = ()
    cursor: int = -1
    light: int = 55
    graphics: bool = False
    rotation: int = 1
    port: int = 0
    online: bool = False
    off: bool = False
    error: str = ""


class PreviewWorker:
    """Only immutable frames and input messages cross the thread boundary."""

    def __init__(self, ssh):
        self.ssh = ssh
        self.cv = Condition()
        self.generation = 0
        self.latest = PreviewFrame(0)
        self.actions = deque(maxlen=512)
        self.closing = False
        # Shutdown joins the worker so it finishes the current guest call and
        # closes the card and socket before the session directory is removed.
        self.thread = Thread(target=self.run, name="PiOS ARM preview")
        self.thread.start()

    def reset(self):
        with self.cv:
            self.generation += 1
            self.latest = PreviewFrame(self.generation)
            self.actions.clear()
            self.cv.notify_all()

    def read(self):
        with self.cv:
            return self.latest

    def keys(self, *keys):
        with self.cv:
            self.actions.append(("keys", keys))
            self.cv.notify_all()

    def power(self, pressed):
        with self.cv:
            self.actions.append(("power", pressed))
            self.cv.notify_all()

    def close(self):
        with self.cv:
            self.closing = True
            self.cv.notify_all()
        self.thread.join()

    def publish(self, frame):
        with self.cv:
            if frame.generation == self.generation:
                self.latest = frame

    @staticmethod
    def snapshot(vita, frame):
        flags = dict(light=vita.light,
                     online=bool(vita.cpu.mem_read(vita.addr["online"], 1)[0]),
                     off=bool(vita.cpu.mem_read(vita.addr["shutdown_pending"], 1)[0]))
        if vita.frames != frame.number:
            flags.update(number=vita.frames, pixels=bytes(vita.display_pixels()),
                         lines=tuple(vita.lines), cursor=vita.cursor_x,
                         graphics=any(vita.cpu.mem_read(vita.addr["fb_owner"], 4)),
                         rotation=preview_rotation(vita))
        if any(getattr(frame, k) != value for k, value in flags.items()):
            return replace(frame, **flags)
        return frame

    def run(self):
        vita = None
        generation = 0

        def release():
            nonlocal vita
            try:
                if vita is not None:
                    vita.close()
            finally:
                vita = None
                self.ssh.stop_guest()

        try:
            while True:
                with self.cv:
                    self.cv.wait_for(lambda: self.closing or generation != self.generation or vita is not None)
                    if self.closing:
                        return
                    next_generation = self.generation
                    actions = list(self.actions)
                    self.actions.clear()
                if next_generation != generation:
                    generation = next_generation
                    frame = PreviewFrame(generation)
                    try:
                        release()
                        LOGGER.info("ARM reset, simulated peripherals")
                        vita = self.ssh.boot()
                        start = monotonic()
                        frame = self.snapshot(vita, replace(frame, port=self.ssh.port))
                        self.publish(frame)
                    except Exception as exc:
                        LOGGER.exception("SSH preview could not start")
                        self.publish(replace(frame, off=True, error=str(exc)))
                        continue
                tick = monotonic()
                try:
                    # If a press and a release arrived within the same host
                    # turn, let the guest observe the press for one schedule.
                    pressed = vita.power_pressed
                    pulse = pressed
                    for kind, value in actions:
                        if kind == "keys":
                            vita.events.extend(value)
                        else:
                            pressed = value
                            pulse |= pressed
                    vita.power_pressed = pulse
                    self.ssh.step(vita, int((tick - start) * 1000))
                    vita.power_pressed = pressed
                    frame = self.snapshot(vita, frame)
                    self.publish(frame)
                    if frame.off:
                        release()
                except Exception as exc:
                    LOGGER.exception("SSH preview stopped")
                    self.publish(replace(frame, off=True, online=False, error=str(exc)))
                    release()
                # Cap idle consumption at 50 Hz. Never hold the mailbox lock
                # while ARM code, authentication or card I/O is running.
                with self.cv:
                    self.cv.wait_for(lambda: self.closing or self.generation != generation,
                                     timeout=max(0, tick + 0.020 - monotonic()))
        finally:
            release()
