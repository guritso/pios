"""Bounded HTTP GET transport. The device selects the URL and verifies content."""
import os
import re
from http.client import HTTPException
from pathlib import Path
from urllib.parse import urlsplit
from urllib.request import HTTPRedirectHandler, build_opener

GET = re.compile(r"([0-9a-f]{8}) GET (https?://[A-Za-z0-9._:/-]+)")


class NoRedirect(HTTPRedirectHandler):
    def redirect_request(self, *args):
        return None


def allowed_origins():
    value = os.environ.get("PIOS_HTTP_ORIGINS")
    if value is None:
        config = Path(os.environ.get("XDG_CONFIG_HOME") or Path.home() / ".config")
        try:
            value = (config / "pios" / "http-origins").read_text(encoding="ascii")
        except FileNotFoundError:
            return []
    return value.split()


def fetch_bytes(url, limit):
    try:
        parts = urlsplit(url)
        origin = parts.scheme + "://" + parts.netloc
        if not parts.hostname or origin not in allowed_origins():
            raise PermissionError("origin not enabled")
        with build_opener(NoRedirect).open(url, timeout=10) as response:
            data = response.read(limit + 1)
            if response.status != 200 or not 0 < len(data) <= limit:
                raise ValueError("invalid response length or status")
            return data
    except HTTPException as exc:
        raise OSError("HTTP transfer failed") from exc
