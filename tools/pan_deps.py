"""Fetch pinned networking components for the optional personal ARM build."""
import subprocess
import tempfile
from pathlib import Path

SOURCES = {
    "btstack": ("bluekitchen/btstack", "80847419689c627717684551d3dde0e8c47299cf",
                ["src", "platform/embedded", "platform/lwip", "3rd-party/bluedroid/encoder"]),
    "lwip": ("lwip-tcpip/lwip", "77dcd25a72509eb83f72b033d219b1d40cd8eb95", ["src"]),
    "wolfssl": ("wolfSSL/wolfssl", "e45c9bb894c69176b7c1b8c45aa04fbe258a3370",
                ["wolfssl", "wolfcrypt/src", "src"]),
    "wolfssh": ("wolfSSL/wolfssh", "46b7c2585073e7bed4197b10b84127d5aae6e3cb",
                ["wolfssh", "src"]),
}


def main():
    root = Path("build-pan-src")
    root.mkdir(exist_ok=True)
    for name, (repo, commit, paths) in SOURCES.items():
        target = root / name
        if not target.exists():
            with tempfile.TemporaryDirectory(dir=root) as tmp:
                folder = Path(tmp) / name
                subprocess.run(["git", "init", "-q", str(folder)], check=True)
                git = ["git", "-C", str(folder)]
                subprocess.run(git + ["sparse-checkout", "set", "--cone", *paths], check=True)
                subprocess.run(git + ["remote", "add", "origin",
                                       "https://github.com/" + repo + ".git"], check=True)
                subprocess.run(git + ["fetch", "--depth=1", "--filter=blob:none",
                                       "origin", commit], check=True)
                subprocess.run(git + ["checkout", "-q", "--detach", commit], check=True)
                folder.rename(target)
        if subprocess.check_output(["git", "-C", str(target), "rev-parse", "HEAD"],
                                   text=True).strip() != commit:
            raise SystemExit(f"{name} revision mismatch in {target}")
        # Older checkouts contained only wolfCrypt. Expand the same pinned
        # tree rather than fetching a different TLS release.
        if name == "wolfssl" and not (target / "src" / "ssl.c").is_file():
            subprocess.run(["git", "-C", str(target), "sparse-checkout", "add",
                            "src"], check=True)
        if name == "btstack" and not (target / "3rd-party" / "bluedroid" / "encoder" / "srce" / "sbc_encoder.c").is_file():
            subprocess.run(["git", "-C", str(target), "sparse-checkout", "add",
                            "3rd-party/bluedroid/encoder"], check=True)


if __name__ == "__main__":
    main()
