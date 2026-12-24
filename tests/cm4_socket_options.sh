#!/bin/bash
# Exercise the real CM4 worker code with the same lwIP PCB flag definitions.
set -eu
cd "$(dirname "$0")/.."
lw=build-pan-src/lwip/src
mkdir -p build
cc -std=gnu99 -O1 -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -Wno-pointer-to-int-cast -Wno-int-to-pointer-cast \
    -Inet/cm4 -Inet/pan -I"$lw/include" tests/cm4_socket_options.c \
    "$lw"/core/{init,def,inet_chksum,ip,mem,memp,netif,pbuf,sys,tcp,tcp_in,tcp_out,timeouts,udp,dns}.c \
    "$lw"/core/ipv4/{icmp,ip4,ip4_addr,dhcp,acd,etharp}.c \
    "$lw"/netif/ethernet.c -o build/test-cm4-socket-options
build/test-cm4-socket-options
