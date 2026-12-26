# 2026-12-26 libkc705: stream start (t15 image), host side only

## Findings (board test 2026-12-26 and the DDR3 thread's E1-E4 logs, ~/kc705_builds/t15-6d79d02/boardtest/logs/F_E*.log)
1. Every stream on a t15 image starts with a 32-byte header-only fragment (copies of the first 16 bytes of the next two headers). libkc705 framed it as the header of a 65504-byte packet and glued the real first packet to it: packet 0 came out with timestamp 0xC7050002 and epoch 0 (bench log "#1 seq=0 ... ts_lo=0xc7050002 epoch=0 lost=65504"), and `dma_read_kib 0` (one packet per read) returned no packets at all (the real SOB packet was swallowed, everything after it is "stale before SOB").
2. The first large read (256 KiB or 1 MiB) of a stream returns short (k x 65536 + 48..2976 bytes) and the driver drops the rest of the packet it ended in: exactly one packet lost per start (E1, E2 N=1/8/16/100, E3 wait 0.5 s, E4 hold 5 ms all the same). Only 64 KiB reads never lose.

## Changes
- `PacketFramer.hpp` `staleStartRead()` and `XdmaRxLink`: the first read of a link that is shorter than a header, or shorter than the packet its own header announces, is dropped (counted) and does not reach the framer.
- Auto read size: large reads only from 900 MB/s (ORx /2 and /1); /4 and /8 now use one descriptor-sized (64 KiB) read per packet and lose nothing in the E-logs. `dma_read_kib N` still forces large reads.
- Tests: `Pcie.RxLinkSkipsHeaderOnlyFragmentBeforeFirstPacket` (fails without the fix), `Pcie.StaleStartReadClassification`. ctest 106/106.

## Expectations on the board (to verify)
- `orx_stream_bench 3 5`, `2 5`: 245.7 / 491.4 MB/s, 0 seq errors, overflows 0, first packet timestamp valid; `dma_read_kib 0` also receives packets.
- /2 (983 MB/s) still uses large reads: expected to keep the one-packet loss at start (and the throughput of the large path); candidates to remove it: issue the first large read before ORX.CTRL.ENABLE, or queue several 64 KiB reads with AIO (C2H AioReader). Both need board time.

## Board experiment plan (tools/board-test/run_c2h_experiments.sh, c2h_probe.c; scanner dry-tested offline on synthetic streams)
Only ORX.CTRL / DECIM / SRC are written; each probe ends with ORX.CTRL=2 and DECIM 0. Expected:
- (a) bench /8 and /4 x3: 245.7 / 491.4 MB/s, 0 seq errors, overflows 0; (a2) `dma_read_kib 0`: packets > 0, 0 seq errors.
- (b) read64 at /4 and /2: /4 loss-free; /2 either keeps 983 MB/s without overflow (then large reads are not needed anywhere) or overflows (then /2 needs (c)).
- (c1) bigpre: if the first large read is blocked before data arrives, it should come back whole (no short read, 0 resyncs) -> then large reads can be issued before ENABLE; otherwise it shows the same short read + one lost packet.
- (c2) aio depth 8 / 16: loss-free and in submission order (order violations 0) at /2 would make large reads unnecessary.

## Board results 2026-12-26 (t15 6d79d02 + FW 4c898af, PCIe Gen2 x4; log docs/board-tests/2026-12-26-orx-switch/c2h_experiments.log)
Experiments with 285c222 (before the second fix):
- (a) bench /8 first run OK, then 0 packets in the next runs; /2 0 packets: the fragment filter alone was not enough. Debug print showed stale whole packets of the old stream (seq 7506) arriving before the fragment, and the first packet of the new stream cut by it.
- (b) 64 KiB blocking reads: /2 983.5 MB/s, no overflow (the code comment "tops out near 975 MB/s" is outdated). /4 fine.
- (c1) read issued before ENABLE: 1 MiB read came back whole once (0 lost), twice lost one packet; 256 KiB always lost one. Not reliable.
- (c2) AIO depth 8/16: ordered, but 924 MB/s at /2 and FPGA overflows (2.7k) at /2 and /4: worse than blocking reads.
Second fix (this commit): `drainLeftovers()` when the Rx link is opened (before ORX.CTRL.ENABLE: read and discard until the channel is quiet 50 ms, at most 2 s), first-read filter kept until the first SOB packet (or 64 reads), auto read size is one packet (64 KiB) at every rate (large reads only from 1.5 GB/s, i.e. /1 never at this link speed; `dma_read_kib N` still forces them).
Result: bench /8, /4, /2 x5 s and /2 x30 s (450216 packets): 0 seq errors, 0 FPGA overflows; `dma_read_kib 0` OK. /1 (1966 MB/s) still link-limited: 1570 MB/s, ~7500 seq errors, overflows (expected, as before).
ctest 107/107.
