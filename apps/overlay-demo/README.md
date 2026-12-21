# Overlay demo

Build with `make -C apps/overlay-demo`. Run the resulting ELF on a
PiOS with `/dev/overlay0`; over SSH, set `DISPLAY=:0`. A small badge
appears for four seconds. The demo uses neither `/dev/fb0` nor the
keypad, so a game can keep both open. Closing the overlay descriptor
removes the badge.

`demo.c` is a standalone example of constructing and submitting one
little-endian RGB565 packet. Run `make -C apps/overlay-demo check`
against an already built ARM image to exercise the demo and the
overlay device ABI on a disposable guest SD image.
