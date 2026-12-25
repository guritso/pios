# Native Bluetooth A2DP Source

PiOS uses the existing SC6531E HCI transport and pinned BTstack
AVDTP/SDP implementation, plus the upstream Bluedroid SBC encoder. It does
not use IP or the analogue codec. No speaker amplifier registers are touched.
The existing controller limit is still one ACL peer: use the selected bonded
PC or speaker. PAN and A2DP can share that peer; the PC need not provide PAN
for an audio-only session after pausing PAN locally.

From a local hardware TTY or a terminal emulator descended from it:

    bt audio on
    bt audio status
    bt audio off

The default audio output is the internal speaker (see [audio.md](audio.md)).
Wait for `A2DP ready` before opening a player. The open descriptor stays
on its selected backend, even if the connection setting changes. Playback uses the generic
`/dev/audio0` PCM interface, default mono signed 16-bit little-endian 8 kHz.
The same scalar channel and rate ioctls as the previous experimental audio
ABI are supported (mono/stereo, 8/16/22.05/32/44.1/48 kHz). A bounded
nonblocking queue resamples to negotiated 44.1 or 48 kHz stereo SBC. No
application-specific kernel path. The first PCM write starts the media stream. It stays active while the
player owns the descriptor, including gaps between sound effects, to
maintain the sink media clock. After close it drains queued PCM and the
receiver tail, then suspends. Explicit off releases AVDTP, not PAN. System mute discards input and unsent packet data while preserving the negotiated stream.
Silence reuse is bit-exact against the pinned encoder; up to two SBC
frames are combined per RTP payload when the negotiated MTU permits.

Physical playback was confirmed on the paired Arch desktop (BlueZ and
PipeWire A2DP Audio Sink), including game sound effects over the final
continuous-stream policy and concurrent PAN access. Sink latency and
performance on other receivers remain hardware-dependent.

Host regression (requires libsbc development headers):

    B=build-pan-src/btstack
    cc -O2 -ffunction-sections -fdata-sections -Wl,--gc-sections \
      -DPIOS_PAN -I. -Iinclude -Inet/pan -I"$B/src" \
      -I"$B/3rd-party/bluedroid/encoder/include" tests/a2dp_audio.c \
      "$B/src/btstack_util.c" "$B/src/classic/btstack_sbc_encoder_bluedroid.c" \
      "$B"/3rd-party/bluedroid/encoder/srce/*.c -lsbc -o build/test-a2dp
    build/test-a2dp

The protocol boundary is mocked in this fixture. Actual SBC frames are
decoded independently by libsbc; only silent input is used. The ARM image
links the real BTstack and encoder. An encoded/decoded fixture is not
evidence that the physical controller has negotiated an A2DP stream.
