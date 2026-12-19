#!/bin/sh
# Replace the next USB image; never touch the running Vita or service.
set -eu
input="${1:-build/pios.bin}"
dir="${XDG_STATE_HOME:-$HOME/.local/state}/pios/usb"
test -s "$input"
umask 077
mkdir -p "$dir"
pending=$(mktemp "$dir/.queued.XXXXXXXX")
trap 'rm -f "$pending"' EXIT
cp -- "$input" "$pending"
if [ "${2:-}" = "--direct" ]; then
    digest=$(sha256sum "$pending")
    touch "$dir/${digest%% *}.direct"
fi
mv -fT -- "$pending" "$dir/queued.bin"
sha256sum "$dir/queued.bin"
