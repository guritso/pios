# Bluetooth audio: PiOS as an A2DP source

Send audio to a **sink** such as headphones or a Linux desktop configured for A2DP reception. The phone is the source, not a Bluetooth speaker. A previously tested sink is BlueZ with PipeWire. The controller supports one connected ACL peer: PAN and audio can share that peer, but cannot target two different peers simultaneously. A sink need not offer internet access.

From the local handset terminal or its local graphical terminal:

```sh
bt audio on
bt audio status
# Start a PCM player only after the status reports A2DP ready.
bt audio off
```

An open `/dev/audio0` stays on its original backend. Close/reopen after a route change; `bt audio off` releases AVDTP without intentionally tearing down PAN. For format, volume, mute and backpressure, see [PCM playback](audio.md).

The [A2DP source](../net/pan/a2dp_audio.c) uses BTstack AVDTP/SDP and a Bluedroid SBC encoder, not IP or the analog codec. It resamples into negotiated 44.1 or 48 kHz stereo, starts the stream on the first nonempty PCM write, and keeps the media clock running through gaps while the player owns the descriptor. Closing drains queued input/receiver tail before suspension. Receiver buffering affects latency.

On the tested handset/desktop pair, audible playback and PAN traffic coexisted. One 8 kHz mono run accepted 103,863 input samples and sent 2,482 RTP packets without a reported transport error. This is not a latency guarantee or validation of other sinks. `make check-audio` independently decodes SBC frames with libsbc in a [host fixture](../tests/a2dp_audio.c); the fixture mocks protocol events and does not establish over-the-air negotiation.
