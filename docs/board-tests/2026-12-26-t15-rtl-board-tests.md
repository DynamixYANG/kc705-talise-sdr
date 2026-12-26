# t15 (6d79d02) RTL board tests and the first-big-read packet loss, 2026-12-25 / 26

Image: board-6d79d02-t15 (T15 UDP FIFOs 16 KB, T21 Rx slots in DBG meters / STAT, T23 TDD per Rx, T19 header v2, T33 ORX.INPUT) with
the v2 firmware (fw-pktv2 4c898af). Timing: WNS +0.019, WHS +0.011, TNS / THS 0, 16 Asynchronous Groups, 0 Timed (unsafe).
Raw logs: host PC `~/kc705_builds/t15-6d79d02/boardtest/` (RESULTS.md, logs/F_E1..F_E4.log, scripts/fexp.py); the release
board-6d79d02-t15 carries the reports.

## Passed
BIST 0 fail (x2); READBACK_RX stalls 0/64; 30 start/stop cycles x2; Tx 120 s clean; two-slot ORx /4 and /8 lossless (/1 and /2 overflow on
PCIe bandwidth); two-slot ARM_RX / READBACK_RX /1../8; header v2 fields on a real stream (version 2, source, orx_input, stride = 1 << DECIM,
epoch +1 per start / FLUSH, lost 0 without overflow, lost > 0 with DISCONT exactly when lost != 0, received + lost = timestamp span);
Tx v2 packets over PCIe; T21 meters / STAT; T23 windows and gate. board_test.py identity FAIL only because it expects the old CAPS value.

## Open finding, closed as host-side: one packet lost at the first big read
At ORx /8 /4 /2 the first multi-descriptor read (256 KiB or 1 MiB) after a stream start returns short (k x 65536 + 48..2976 B) and exactly one
65504-byte packet is missing afterwards. The FPGA reports no loss, no DISCONT. Experiments E1-E4 (raw Python reader on /dev/xdma0_c2h_0,
/8, clean start, 5 runs per case): the loss happens at the first big read in every case, whatever precedes it (no read, 1 / 8 / 16 / 100
single 64 KB reads, 0.5 s wait, 5 ms hold-off). 64 KB-only reads are gapless over 3752 packets. FPGA framing was checked in simulation
(test_flush_c2h_boundaries). Conclusion: XDMA read path, workaround in libkc705 (start with 64 KB reads or resync by seq after the first big
read); no RTL change. After a board power cycle raw readers must write XPORT.SEL = 1 (libkc705 does it on open).
