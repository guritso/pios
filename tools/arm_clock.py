"""Optional host callback for the GUI's instruction-precise Unicorn clock."""

from ctypes import (
    CDLL, POINTER, Structure, byref, c_int, c_size_t, c_uint32, c_uint64, c_void_p, cast, pointer,
)
from functools import lru_cache
from pathlib import Path

from diagnostics import LOGGER

ROOT = Path(__file__).resolve().parents[1]
API_NAMES = ("hook_add", "hook_del", "reg_read", "reg_write", "mem_write", "emu_stop")


class ClockAPI(Structure):
    _fields_ = [(name, c_void_p) for name in API_NAMES]


class ClockState(Structure):
    _fields_ = [("api", POINTER(ClockAPI)), ("steps", c_uint64), ("every", c_uint32), ("error", c_int)]


@lru_cache(maxsize=1)
def libraries():
    import unicorn

    if not unicorn.__version__.startswith("2."):
        raise RuntimeError("the native clock expects Unicorn 2")
    # Use the same wheel that created this engine, not a system libunicorn.
    wheel = Path(unicorn.__file__).resolve().parent
    runtime = CDLL(str(wheel / "lib" / "libunicorn.so.2"))
    helper = CDLL(str(ROOT / "build" / "emulator-arm-clock.so"))
    helper.pios_clock_attach.argtypes = [c_void_p, POINTER(c_size_t), POINTER(ClockState), c_uint64, c_uint64]
    helper.pios_clock_detach.argtypes = [c_void_p, c_size_t, POINTER(ClockAPI)]
    helper.pios_clock_attach.restype = helper.pios_clock_detach.restype = c_int
    helper.pios_service_clock_attach.argtypes = helper.pios_clock_attach.argtypes
    helper.pios_service_clock_attach.restype = c_int
    api = ClockAPI(*(cast(getattr(runtime, "uc_" + name), c_void_p) for name in API_NAMES))
    return helper, runtime, api


class NativeClock:
    def __init__(self, cpu, begin, end, service=False):
        self.helper, self.runtime, self.api = libraries()
        # Unicorn's Python binding does not publish an accessor for its C handle.
        self.engine = cpu._uch
        if not isinstance(self.engine, c_void_p) or not self.engine.value:
            raise TypeError("Unicorn C engine handle unavailable")
        self.state = ClockState()
        self.state.api = pointer(self.api)
        self.hook = c_size_t()
        hook = self.helper.pios_service_clock_attach if service else self.helper.pios_clock_attach
        rc = hook(self.engine, byref(self.hook), byref(self.state), begin, end)
        if rc:
            raise RuntimeError(f"Unicorn rejected the native clock hook: {rc}")

    def close(self):
        if self.hook.value:
            rc = self.helper.pios_clock_detach(self.engine, self.hook, byref(self.api))
            if rc:
                raise RuntimeError(f"Unicorn could not detach the native clock hook: {rc}")
            self.hook = c_size_t()


def attach(cpu, begin, end, service=False):
    try:
        return NativeClock(cpu, begin, end, service)
    except (AttributeError, OSError, RuntimeError, TypeError) as exc:
        LOGGER.debug("native emulator clock unavailable; using Python: %s", exc)
        return None
