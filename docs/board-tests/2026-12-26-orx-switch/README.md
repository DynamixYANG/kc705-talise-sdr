# 2026-12-26 board test: ORx input switch and libkc705 stream start (t15 6d79d02, FW 4c898af)

Host tools: branch (development branch, not published here) 4c898af (kc705ctl, libkc705). Board state restored afterwards: ORX.CTRL 0, DECIM 0, SRC 0, MODE 0, CHAN_MASK 1, ORx1 selected, Tx attenuation 30 dB, radio READY, JESD linked.

## ORx1 / ORx2 switch (`switch_test.py`, `switch_test2.py`, logs)
| item | result |
|---|---|
| idle switch ORx1 -> ORx2 (re-INIT, `kc705ctl orx-input 2 --yes`) | 33.7 s, 33.8 s (second run); radio READY, JESD Tx/ORx linked, Tx1/Tx2 attenuation still 30.00 dB, ORX.INPUT 1 |
| idle switch ORx2 -> ORx1 | 34.2 s; ORX.INPUT 0 |
| switch with a running ORx stream (/8) | CLI stopped the stream, switched (33.7 s), restarted it: first packet after the switch SOB, seq 0, orx_input 0, epoch +1; reader saw 3 read timeouts (-ETIMEDOUT) during the re-INIT, no data. Outage 33.7 s. |
| header `orx_input` | 1 in a stream started under ORx2 (ORX.INPUT 1), 0 after switching back |
| Tx tracking under ORx2 | tracking iterations over 5 s: ORx2 idle: orx2qec +162, tx1/tx2 LOL/QEC +0; ORx1 idle: all +0 (the Tx cals also did not iterate on ORx1 in that window, so a pause cannot be told from "nothing to do" here; the chip's own tracking state reports tx1lol/tx1qec percent 100/0 swapped between the two inputs) |
| ORx2 gain | index 255 for both inputs, unchanged by the switch |
| ORx2 image rejection | NOT measured: needs a known tone at the antenna input; `self_check_irr_db` reads 0xFFFFFFFF (not available) |
| Tx LOL / QEC before and after | NOT measured (no spectrum of the Tx path available through ORx1/20 dB pad was taken); chip status words unchanged apart from the percent fields above |
Notes: epochs/orx_input of the first, header-only 32-byte fragment of a stream are garbage (known, RTL observation 1), so the pre-switch packet set in the log contains a mixed value; filter on SOB/length.

## libkc705 stream start loss (frag_probe.py + bench runs)
- `git diff 943ee8d HEAD -- host/libkc705` (t14c vs now) changes only the `StreamStats` fields I added (lostSamples, epoch, source, orxInput); the C2H read path (PcieTransport.cpp, PacketFramer.hpp, PrefetchRx) is identical to the one that gave 0 errors on t14c. So the host read code did not change between the two images.
- `orx_stream_bench 3 5` (/8) three times: 245.5-245.7 MB/s, 1 seq error each, overflows 0. With `dma_read_kib 256` the same (1 error). With `dma_read_kib 0` (one packet per read): 0 packets in 5 s (the reader blocks in a C2H read issued before ORX.CTRL.ENABLE; large-read mode holds its reads until the stream is enabled, this mode does not; not caused by the v2 change, code unchanged).
- Raw reads (`frag_probe.py`) after FLUSH + start at /8: 64 KiB reads: first read returns 32 bytes (header words of seq0 and seq1: stale), then whole 65536-byte packets starting at stream offset 32, packet seq 0 SOB. 1 MiB / 256 KiB reads from the start: the first read starts with stale bytes (16..64 KB of earlier-stream data, e.g. headers with seq 3 / 63, epoch 36613, lost 31198) and read sizes are not multiples of 65536 (983120, 985744, 1047232, 197824 ...: +16, +2640 ...); packets inside are intact.
- From the RTL thread's replay (B_replay.log): in the first large read the stream offsets of consecutive headers jump by 128144 instead of 65536 (hole of 62608 bytes), again at the next read boundary (71344), and again (128192): the data is missing inside the driver reads, and the bytes handed to the framer contain no header for the lost packet.
Conclusion on the host side: no difference to t14c in the host read path; the differences between the images are on the byte stream: a 32-byte fragment (and stale earlier-stream bytes in 16-byte multiples) before the first SOB, so that all packet starts sit at 32 mod 65536 and the large reads end mid-packet. Whether the loss is the XDMA driver dropping the rest of a descriptor after such an unaligned read (the comment in PcieTransport.cpp describes this for a descriptor-sized read after an unaligned one) or an FPGA effect cannot be told from the host side.
