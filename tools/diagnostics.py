"""Bounded host logs. Never include request data, filenames or exception text."""

import logging
import os
import stat
import sys
import traceback
from logging.handlers import RotatingFileHandler
from pathlib import Path

LOGGER = logging.getLogger("pios")


def fault(operation, exc):
    LOGGER.error(
        "%s %s errno=%s", operation, type(exc).__name__, getattr(exc, "errno", None)
    )


def configure(component):
    directory = Path.home() / ".local/state/pios/log"
    directory.mkdir(parents=True, mode=0o700, exist_ok=True)
    info = directory.lstat()
    if (
        not stat.S_ISDIR(info.st_mode)
        or info.st_uid != os.getuid()
        or info.st_mode & 0o077
    ):
        raise PermissionError("The log directory must be private")
    file = directory / (component + ".log")
    if file.is_symlink():
        raise PermissionError("Log file symlinks are not allowed")
    handler = RotatingFileHandler(
        file, maxBytes=128 * 1024, backupCount=3, encoding="utf8"
    )
    file.chmod(0o600)
    handler.setFormatter(logging.Formatter("%(asctime)s %(levelname)s %(message)s"))
    LOGGER.addHandler(handler)
    LOGGER.setLevel(logging.INFO)
    previous = sys.excepthook

    def crash(kind, value, tb):
        fault("unhandled", value)
        for frame in traceback.extract_tb(tb)[-8:]:
            LOGGER.error(
                "%s:%s %s", Path(frame.filename).name, frame.lineno, frame.name
            )
        previous(kind, value, tb)

    sys.excepthook = crash
    LOGGER.info("start %s", component)
