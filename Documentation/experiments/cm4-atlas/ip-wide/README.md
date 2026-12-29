# Wider CM4 IPv4 lane and asymmetric UDP replies

RAM `7befcc5f7763c12e3eb40c1a0f5ba1a88b17c5b397fb8f433d654dc68f01fd22`.
Follow [ip-wire](../ip-wire/README.md), applying wide.patch to that
isolated snapshot, replacing net/pan/rpc.inc and using the worker,
embed and dual scripts here. Run wide.py with perf.py in mode 0.

The 500-byte TX reservation now contains at most 284 bytes of H4,
a guard at 3010051c, the 192-byte RPC lane at 30100520 and the upper
guard at 301005e0. The PAN ACL data cap remains 240 bytes. Opcode 24
hex extends the second packet span to 88 bytes. IPv4 accepts 44–144
bytes (16–116 bytes of UDP payload). The top nonce bit requests a
44-byte acknowledgement instead of echoing the suffix. The full nonce
and suffix still participate in session and duplicate matching. The
host sends the validated reply length. Other UDP traffic stays on lwIP.

Visible dual Unicorn covered 101 lengths in both modes, changed retries,
43/145 byte rejection, H4 limit, faults and the previous RX tests.
The physical schedule reverses five cases in the second half, keeping
four concurrent sessions and 48 exchanges per loaded GET. The merge
counter is cumulative. This tests size sensitivity without establishing
a specific Bluetooth packet type or controller implementation.

## Physical VITA IV

BT ready in 248 ms. The first run stopped after a suffix assertion
during a loaded 70-byte exchange. Four more retry decisions than the
planned close repeats were recorded. A delayed duplicate is possible
but was not captured. The revised client waits 2.5 s and checks the
reply sequence before comparing the suffix. The [complete repeat](wide.csv)
passed all 600 exchanges (120 compare, 480 direct), no client retries
or reported duplicates. All ten 1 MiB HTTP GETs completed. Cumulative
wire comparisons 240, zero differences or UDP queue drops. Host TX
reported 31 queue-full events, two late completions and no TCP drops.

The merge counter advanced only for full 71- and 144-byte replies,
not for 70-byte replies or 44-byte acknowledgements to either larger
request. This implicates response size for ACK replacement under these
conditions. It does not explain the throughput loss. Two additional
1 MiB controls without UDP reached only 76354 B/s local and 76543 B/s
assisted. The following SSH snapshot failed. This boot does not confirm
the previous 1.82 Mb/s baseline. Keep this revision experimental;
repeat with the same binary before attributing the slowdown to it.
Shutdown requested over SSH.
